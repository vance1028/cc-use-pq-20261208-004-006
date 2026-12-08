#include "delivery/output.hpp"
#include "orders/order_cli.hpp"
#include "orders/order.hpp"

#include <fstream>
#include <iostream>
#include <locale>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace {

constexpr std::string_view usage =
    "Usage: tracer-handoff PLAN OUTPUT [--peak-rss]\n"
    "       tracer-handoff PLAN --check\n"
    "       PLAN may be a tracer-plan or an order-plan (two-order allocation).\n"
    "       The standalone order-handoff command accepts order-plan files only.\n";
struct Arguments {
    std::filesystem::path plan;
    std::filesystem::path destination;
    bool check_only{};
    bool memory{};
};

Arguments parse(int argc, char** argv) {
    if (argc < 3 || argc > 4 || !*argv[1] || !*argv[2]) {
        throw std::invalid_argument("supply a plan and an output directory or --check");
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

void display_plan(const handoff::Plan& plan) {
    std::cout << "cells=" << plan.cell_count() << " periods=" << plan.periods.size()
              << " windows=" << plan.windows.size() << " duration_us=" << plan.duration() << '\n';
    for (std::size_t i = 0; i < plan.periods.size(); ++i) {
        const auto& period = plan.periods[i];
        std::size_t forwards = 0, reversals = 0, closed = 0;
        for (const auto rate : period.pipe_flows) {
            if (rate == 0) {
                ++closed;
            } else if (rate < 0) {
                ++reversals;
            } else {
                ++forwards;
            }
        }
        std::cout << period.name << " max_step_us=" << period.max_step
                  << " end_us=" << plan.period_ends[i] << " forward=" << forwards
                  << " reverse=" << reversals << " closed=" << closed << '\n';
    }
    for (const auto& window : plan.windows) {
        std::cout << window.name << " scheduled_volume_L=" << handoff::planned_volume(plan, window)
                  << " minimum_L=" << window.minimum_volume << '\n';
    }
}

void display_run(const handoff::Plan& plan, const handoff::RunSummary& result, bool report_memory) {
    std::size_t accepted = 0;
    for (const auto& receipt : result.receipts) {
        if (receipt.decision == handoff::Decision::accepted) {
            ++accepted;
        }
    }
    std::cout << "cells=" << plan.cell_count() << " periods=" << result.periods.size()
              << " steps=" << result.steps << " accepted=" << accepted << '/'
              << result.receipts.size() << '\n';
    if (report_memory) {
        if (const auto peak = memory_peak()) {
            std::cout << "peak_rss_KiB=" << *peak << '\n';
        } else {
            throw std::runtime_error("Linux peak resident memory unavailable");
        }
    }
}

int execute(const Arguments& arguments) {
    const auto plan = handoff::load_plan(arguments.plan);
    if (arguments.check_only) {
        display_plan(plan);
        return 0;
    }
    const auto result = handoff::perform(plan);
    handoff::export_bundle(arguments.destination, plan, result);
    display_run(plan, result, arguments.memory);
    return 0;
}

}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        return 0;
    }
    try {
        const auto arguments = parse(argc, argv);
        if (handoff::orders::looks_like_order_plan(arguments.plan)) {
            handoff::orders::CliArgs order_args{arguments.plan, arguments.destination,
                                                 arguments.check_only, arguments.memory};
            handoff::orders::execute_cli(order_args);
            return 0;
        }
        return execute(arguments);
    } catch (const std::invalid_argument& error) {
        std::cerr << error.what() << '\n' << usage;
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "tracer-handoff: " << error.what() << '\n';
        return 1;
    }
}
