#include "orders/order_cli.hpp"

#include "orders/order_output.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <locale>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace handoff::orders {
namespace {

constexpr std::string_view usage =
    "Usage: order-handoff ORDER_PLAN OUTPUT [--peak-rss]\n"
    "       order-handoff ORDER_PLAN --check\n";

std::optional<std::size_t> memory_peak() {
    std::ifstream status("/proc/self/status");
    status.imbue(std::locale::classic());
    for (std::string field; std::getline(status, field);) {
        if (field.rfind("VmHWM:", 0) == 0) {
            const auto digits = field.find_first_of("0123456789");
            if (digits != std::string::npos && field.find("kB", digits) != std::string::npos) {
                return std::stoull(field.substr(digits));
            }
        }
    }
    return std::nullopt;
}

void display_check(const OrderPlan& plan) {
    std::cout << "order-check cells=" << plan.total_cells() << " orders=" << plan.orders.size()
              << " routes=" << plan.routes.size()
              << " inflow_segments=" << plan.inflow.size() << " horizon_us=" << plan.horizon()
              << " step_us=" << plan.requested_step << '\n';
    long double inflow_l = 0;
    for (const auto& segment : plan.inflow) {
        inflow_l += static_cast<long double>(segment.rate) * (segment.end - segment.begin) /
                    1000000000.0L;
    }
    std::cout << "planned_inflow_L=" << inflow_l << '\n';
    if (plan.branch.has_value()) {
        std::cout << "branch " << plan.branch->name << " cells=" << plan.branch->cells
                  << " litres=" << plan.branch->litres << '\n';
    }
    for (const auto& route : plan.routes) {
        std::cout << "route " << route.name << " role="
                  << (route.role == RouteRole::receive ? "receive" : "bypass")
                  << " cells=" << route.line.cells << " litres=" << route.line.litres << '\n';
    }
    for (const auto& order : plan.orders) {
        std::cout << "order " << order.name << " window=" << order.begin << ".." << order.end
                  << " cap_mg_L=" << order.max_assay << " quota_L="
                  << static_cast<double>(order.quota_litres)
                  << " priority=" << order.priority << '\n';
    }
}

void display_run(const OrderPlan& plan, const OrderRun& run, bool report_memory) {
    std::size_t qualified = 0;
    long double received = 0;
    for (const auto& order : run.orders) {
        received += order.received.volume;
        if (order.status == "received") {
            ++qualified;
        }
    }
    std::cout << "order-run cells=" << plan.total_cells() << " orders=" << plan.orders.size()
              << " routes=" << plan.routes.size() << " steps=" << run.steps
              << " qualified=" << qualified << '/' << run.orders.size() << '\n';
    std::cout << "inflow_L=" << run.inflow_volume << " received_L=" << received
              << " bypass_L=" << run.bypass_volume
              << " bypass_quality_L=" << run.bypass_quality_volume << '\n';
    if (report_memory) {
        if (const auto peak = memory_peak()) {
            std::cout << "peak_rss_KiB=" << *peak << '\n';
        } else {
            throw std::runtime_error("Linux peak resident memory unavailable");
        }
    }
}

}  // namespace

CliArgs parse_cli(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        std::exit(0);
    }
    if (argc < 3 || argc > 4 || !*argv[1] || !*argv[2]) {
        throw std::invalid_argument("supply an order plan and an output directory or --check");
    }
    if (std::string_view(argv[2]) == "--check" && argc == 3) {
        return {argv[1], {}, true, false};
    }
    if (std::string_view(argv[2]).substr(0, 2) == "--" ||
        (argc == 4 && std::string_view(argv[3]) != "--peak-rss")) {
        throw std::invalid_argument("unknown option");
    }
    return {argv[1], argv[2], false, argc == 4};
}

void execute_cli(const CliArgs& args) {
    const auto plan = load_order_plan(args.plan);
    if (args.check_only) {
        display_check(plan);
        return;
    }
    const auto run = run_orders(plan);
    export_order_bundle(args.destination, plan, run);
    display_run(plan, run, args.memory);
}

}  // namespace handoff::orders
