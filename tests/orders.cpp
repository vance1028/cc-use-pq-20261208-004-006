#include "orders/order.hpp"
#include "orders/order_output.hpp"
#include "tests/support.hpp"

#include <cmath>
#include <sstream>

namespace {
using namespace test;
using namespace handoff;
using namespace handoff::orders;

const OrderOutcome& outcome_named(const OrderRun& run, const std::string& name) {
    for (const auto& order : run.orders) {
        if (order.spec.name == name) {
            return order;
        }
    }
    throw std::runtime_error("missing order result: " + name);
}

const SwitchRecord* switch_named(const OrderRun& run, const std::string& type,
                                const std::string& detail_contains) {
    const SwitchRecord* found = nullptr;
    for (const auto& sw : run.switches) {
        if (sw.type == type && sw.detail.find(detail_contains) != std::string::npos) {
            if (found != nullptr) {
                throw std::runtime_error("duplicate switch record");
            }
            found = &sw;
        }
    }
    return found;
}

OrderPlan decode_order(const std::string& source) {
    std::istringstream in(source);
    return read_order_plan(in);
}

const char* const deadline_scenario = R"(# async deadlines, quality crossing, priority cascade
order-plan 1
step 100000
route recv_line receive 8 8 0
route bypass_line bypass 8 8 0
inflow 0 1000000 2000 4
inflow 1000000 2000000 2000 9
inflow 2000000 3000000 1000 3
inflow 3000000 4000000 0 0
order alpha 200000 3200000 5 2.5 1
order beta 1500000 4000000 10 3 2
)";

void async_deadlines_quality_and_priority_cascade() {
    auto plan = decode_order(deadline_scenario);
    compile_order_plan(plan);
    const auto run = run_orders(plan);

    const auto& alpha = outcome_named(run, "alpha");
    const auto& beta = outcome_named(run, "beta");
    close(alpha.received.volume, 2.5, 1e-12, "alpha fills its quota across segments");
    close(alpha.received.mass, 9.1, 1e-10, "alpha weighted tracer mass");
    close(alpha.received.assay(), 3.64, 1e-11, "alpha cumulative flow-weighted assay");
    check(alpha.status == "received" && alpha.note == "ok", "alpha qualified reception");

    close(beta.received.volume, 1.1, 1e-12, "beta inherits the quality segment and quota remainder");
    close(beta.received.mass, 9.3, 1e-10, "beta mass");
    close(beta.received.assay(), 9.3 / 1.1, 1e-11, "beta assay is volume weighted");
    check(beta.status == "received", "beta received");

    close(run.bypass_idle_volume, 0.4, 1e-12, "flow before any order opens bypasses");
    close(run.bypass_quality_volume, 1.0, 1e-12, "over-cap segment bypasses alpha while beta closed");
    close(run.bypass_volume, 1.4, 1e-12, "total bypass volume");
    close(run.bypass_mass, 10.6, 1e-10, "bypass mass splits 1.6 idle + 9 over quality");

    close(run.inflow_volume, 5.0, 1e-12, "exogenous total is fixed by inflow records");
    close(run.inflow_mass, 29.0, 1e-10, "incoming mass");
    long double assigned = 0, assigned_mass = 0;
    for (const auto& row : run.assignments) {
        assigned += row.volume;
        assigned_mass += row.mass;
    }
    close(static_cast<double>(assigned), 5.0, 1e-12, "every litre is routed exactly once");
    close(static_cast<double>(assigned_mass), 29.0, 1e-9, "every milligram is routed exactly once");

    // The alpha quota exhaustion is logged at the exact filling instant, and
    // the route signature switches at the following step boundary.
    const auto* exhausted = switch_named(run, "quota_exhausted", "alpha");
    check(exhausted != nullptr, "alpha quota exhaustion switch recorded");
    close(static_cast<double>(exhausted->time_us), 2900000.0, 1.0, "alpha fills at 2.9 s");
    check(switch_named(run, "order_open", "alpha") != nullptr, "alpha open switch");
    check(switch_named(run, "order_close", "alpha") != nullptr, "alpha deadline switch");

    // Gate audit jointly records quality, deadline and quota at each step.
    bool saw_quality_block = false, saw_quota_full = false;
    for (const auto& gate : run.gates) {
        if (gate.order == "alpha" && gate.outcome == "skipped_quality") {
            saw_quality_block = true;
        }
        if (gate.order == "alpha" && gate.outcome == "skipped_quota_full") {
            saw_quota_full = true;
        }
    }
    check(saw_quality_block && saw_quota_full, "all three gate factors appear in the audit");

    // Both actual route lines reconcile their own inventory.
    for (const auto& line : run.lines) {
        close(line.residual(), 0.0, 1e-9 * (line.before_mass + line.after_mass + 1.0),
              "route line mass inventory reconciles: " + line.spec.name);
    }
    const auto& recv = run.lines.front();
    const auto& bypass = run.lines.back();
    check(recv.role == "receive" && bypass.role == "bypass", "two mutually exclusive routes");
    close(static_cast<double>(recv.in_mass), static_cast<double>(alpha.received.mass + beta.received.mass),
          1e-9, "receive line inlet equals both order allocations");
    close(static_cast<double>(bypass.in_mass), static_cast<double>(run.bypass_mass), 1e-9,
          "bypass line inlet equals bypass allocations");
}

void low_remaining_quota_continues_same_step() {
    const char* source = R"(order-plan 1
step 100000
route recv_line receive 4 4 0
route bypass_line bypass 4 4 0
inflow 0 1000000 3000 2
order a_first 0 1000000 10 1 1
order b_second 0 1000000 10 100 2
)";
    const auto run = run_orders(decode_order(source));
    const auto& a = outcome_named(run, "a_first");
    const auto& b = outcome_named(run, "b_second");
    close(a.received.volume, 1.0, 1e-13, "first order uses its low quota exactly");
    close(a.received.mass, 2.0, 1e-11, "first order mass at constant assay");
    close(b.received.volume, 2.0, 1e-12, "same-step remainder continues to second order");
    close(b.received.mass, 4.0, 1e-11, "second order mass");
    check(run.bypass_volume == 0, "nothing left for bypass when the second quota is ample");

    const auto* exhausted = switch_named(run, "quota_exhausted", "a_first");
    check(exhausted != nullptr, "low quota exhaustion switch exists");
    close(static_cast<double>(exhausted->time_us), 333333.333333, 1e-3,
          "exhaustion interpolated inside the contested step");
    bool split_step = false;
    for (const auto& row : run.assignments) {
        if (row.begin == 300000 && row.end == 400000 && row.order == "a_first" &&
            std::abs(static_cast<double>(row.volume) - 0.1) < 1e-12) {
            split_step = true;
        }
    }
    check(split_step, "the exhaustion step carries the exact 0.1 L final slice");
}

void asynchronous_deadlines_leave_middle_to_bypass() {
    const char* source = R"(order-plan 1
step 50000
route recv_line receive 16 16 0
route bypass_line bypass 16 16 0
inflow 0 2000000 1000 6
order early 0 500000 10 100 1
order late 1000000 2000000 10 100 1
)";
    const auto run = run_orders(decode_order(source));
    close(outcome_named(run, "early").received.volume, 0.5, 1e-12, "early order before its deadline");
    close(outcome_named(run, "early").received.mass, 3.0, 1e-10, "early mass");
    close(outcome_named(run, "late").received.volume, 1.0, 1e-12, "late order after its open time");
    close(outcome_named(run, "late").received.mass, 6.0, 1e-10, "late mass");
    close(run.bypass_idle_volume, 0.5, 1e-12, "gap between async windows goes bypass");
    check(outcome_named(run, "early").status == "received" &&
              outcome_named(run, "late").status == "received",
          "both async orders qualified");
    const auto* close_early = switch_named(run, "order_close", "early");
    check(close_early != nullptr && close_early->time_us == 500000, "early deadline at exact us");
    const auto* open_late = switch_named(run, "order_open", "late");
    check(open_late != nullptr && open_late->time_us == 1000000, "late opening at exact us");
}

void quota_is_never_recomputed_across_segments() {
    // Two incoming segments act as separate windows/phases. The order spans
    // both and its single quota must be consumed once, not reset per segment.
    const char* source = R"(order-plan 1
step 100000
route recv_line receive 2 2 0
route bypass_line bypass 2 2 0
inflow 0 1000000 600 2
inflow 1000000 2000000 600 2
order spanning 0 2000000 10 1 1
)";
    const auto run = run_orders(decode_order(source));
    const auto& order = outcome_named(run, "spanning");
    close(order.received.volume, 1.0, 1e-12, "quota persists across the segment boundary");
    close(order.received.mass, 2.0, 1e-10, "persistent quota mass");
    close(run.bypass_volume, 0.2, 1e-12, "the second segment's leftover bypasses once quota is gone");
    const auto* exhausted = switch_named(run, "quota_exhausted", "spanning");
    check(exhausted != nullptr, "single exhaustion for the whole cross-window order");
}

void quality_crossing_routes_over_limit_to_bypass() {
    const char* source = R"(order-plan 1
step 100000
route recv_line receive 4 4 0
route bypass_line bypass 4 4 0
inflow 0 1000000 1000 12
inflow 1000000 2000000 1000 8
order cap_five 0 2000000 5 100 1
order cap_ten 0 2000000 10 100 2
)";
    const auto run = run_orders(decode_order(source));
    // First segment c=12 exceeds both caps: 1.0 L / 12 mg is over-limit bypass.
    close(run.bypass_quality_volume, 1.0, 1e-12, "quality越线 bucket");
    close(run.bypass_mass, 12.0, 1e-9, "over-limit mass");
    check(outcome_named(run, "cap_five").received.volume == 0, "cap-five order never receives");
    check(outcome_named(run, "cap_five").note == "quality_over_cap", "cap-five note");
    // Second segment c=8 passes cap_ten but not cap_five; priority still puts
    // cap_five first, which is blocked, so cap_ten takes the whole 1.0 L.
    const auto& ten = outcome_named(run, "cap_ten");
    close(ten.received.volume, 1.0, 1e-12, "higher cap order takes the qualifying segment");
    close(ten.received.mass, 8.0, 1e-10, "qualifying mass");
}

void priority_starvation_and_equal_priority_tie() {
    const char* starved = R"(order-plan 1
step 100000
route recv_line receive 4 4 0
route bypass_line bypass 4 4 0
inflow 0 1000000 500 2
order high 0 1000000 10 100 1
order low 0 1000000 10 100 2
)";
    const auto run = run_orders(decode_order(starved));
    close(outcome_named(run, "high").received.volume, 0.5, 1e-12, "high priority takes all scarce flow");
    check(outcome_named(run, "low").received.volume == 0, "low priority is starved");
    check(outcome_named(run, "low").status == "no_material" &&
              outcome_named(run, "low").note == "priority_starved",
          "starved order is reported as 未获料 with cause");

    const char* tie = R"(order-plan 1
step 100000
route recv_line receive 4 4 0
route bypass_line bypass 4 4 0
inflow 0 1000000 500 2
order first_declared 0 1000000 10 100 7
order second_declared 0 1000000 10 100 7
)";
    const auto tied = run_orders(decode_order(tie));
    close(outcome_named(tied, "first_declared").received.volume, 0.5, 1e-12,
          "equal priority resolves by declaration order");
    check(outcome_named(tied, "second_declared").received.volume == 0, "later equal-priority order waits");
}

void deadline_before_arrival_is_no_material() {
    const char* source = R"(order-plan 1
step 100000
route recv_line receive 4 4 0
route bypass_line bypass 4 4 0
inflow 0 1000000 0 0
inflow 1000000 2000000 1000 2
order too_early 0 500000 10 10 1
)";
    const auto run = run_orders(decode_order(source));
    const auto& order = outcome_named(run, "too_early");
    check(order.status == "no_material" && order.note == "outside_window",
          "order deadline passes before the incoming stream arrives");
    close(run.bypass_idle_volume, 1.0, 1e-12, "the later stream has no open order and bypasses");
    check(run.orders[0].assignments == 0, "no allocation was ever attributed");
}

void single_cell_line_inventory_matches_hand_reference() {
    OrderPlan plan;
    plan.requested_step = 1000000;
    plan.routes = {
        {"recv", RouteRole::receive, {"recv", 1, 100.0, 0.0}},
        {"bypass", RouteRole::bypass, {"bypass", 1, 100.0, 0.0}},
    };
    plan.inflow = {{0, 2000000, 1000, 5.0}};
    plan.orders = {{"tank", 0, 2000000, 100.0, 1000.0L, 1}};
    compile_order_plan(plan);
    const auto run = run_orders(plan);
    check(run.steps == 2, "one-second steps over two seconds");
    const auto& recv = run.lines[0];
    check(recv.role == "receive", "receive line first");
    close(recv.after_mass, 9.95, 1e-12, "two-step well-mixed tank reference");
    close(static_cast<double>(recv.out_mass), 0.05, 1e-12, "first-step outlet uses old cell value");
    close(static_cast<double>(recv.in_mass), 10.0, 1e-12, "ten milligrams entered");
    close(recv.residual(), 0.0, 1e-12, "inventory identity");
    close(run.orders[0].received.volume, 2.0, 1e-12, "order receives the whole two litres");
}

void branch_transport_feeds_switch_quality() {
    const char* source = R"(order-plan 1
step 100000
branch feed_branch 2 2 0
route recv_line receive 4 4 0
route bypass_line bypass 4 4 0
inflow 0 1000000 1000 8
order accepts 0 1000000 10 100 1
)";
    const auto run = run_orders(decode_order(source));
    const auto& order = outcome_named(run, "accepts");
    close(order.received.volume, 1.0, 1e-12, "branch throughput volume still partitions by volume");
    check(order.received.mass >= 0.0 && order.received.mass < 8.0,
          "the shared branch holdup delays part of the tracer to the switch");
    check(run.lines.size() == 3 && run.lines[0].role == "branch", "branch line reported first");
    const auto& branch = run.lines[0];
    close(static_cast<double>(branch.in_mass), 8.0, 1e-10, "branch receives the declared feed mass");
    close(static_cast<double>(branch.out_mass), static_cast<double>(order.received.mass), 1e-9,
          "order mass is exactly the mass the branch delivered to the switch");
    close(branch.after_mass, 8.0 - static_cast<double>(branch.out_mass), 1e-9,
          "tracer retained in the shared branch is the end-of-window branch inventory");
    for (const auto& line : run.lines) {
        close(line.residual(), 0.0, 1e-9, "branch-backed run conserves each line");
    }
}

void decimal_quota_aligned_to_slices_has_no_phantom_rows() {
    // Natural decimal quota 0.1 L aligns with one 1000 mL/s * 100000 us slice
    // (0.1 L). A double-widened quota used to leave a ~5e-18 residue that
    // fabricated a second order row and a bogus exhaustion switch.
    const char* source = R"(order-plan 1
step 100000
route recv_line receive 2 2 0
route bypass_line bypass 2 2 0
inflow 0 1000000 1000 5
order decimal_one 0 1000000 10 0.1 1
)";
    const auto run = run_orders(decode_order(source));
    const auto& order = outcome_named(run, "decimal_one");
    close(order.received.volume, 0.1, 1e-15, "decimal quota filled exactly once");
    check(order.assignments == 1, "exactly one order allocation row, no phantom slices");
    std::size_t exhaustion_rows = 0;
    for (const auto& sw : run.switches) {
        if (sw.type == "quota_exhausted" && sw.detail.find("decimal_one") != std::string::npos) {
            ++exhaustion_rows;
            close(static_cast<double>(sw.volume), 0.1, 1e-12, "exhaustion record carries the real slice");
        }
    }
    check(exhaustion_rows == 1, "exactly one quota exhaustion switch");
    for (const auto& row : run.assignments) {
        if (row.kind == AssignmentKind::order) {
            check(row.volume >= 1e-9L, "no sub-physical phantom order allocation");
        }
    }
    close(run.bypass_volume, 0.9, 1e-12, "remaining nine slices bypass after quota full");
}

void mixed_quota_and_quality_cause_is_quality_bucket() {
    // A (priority 1, cap 100) exhausts its 0.1 L quota in the first step.
    // B (priority 2, cap 5) still has quota room but the constant assay 9 is
    // over its cap for every later step. The residual must be tagged
    // quality_over_limit (the only order with capacity left is quality-blocked).
    const char* source = R"(order-plan 1
step 100000
route recv_line receive 2 2 0
route bypass_line bypass 2 2 0
inflow 0 1000000 1000 9
order exhaust_first 0 1000000 100 0.1 1
order over_cap_second 0 1000000 5 100 2
)";
    const auto run = run_orders(decode_order(source));
    close(outcome_named(run, "exhaust_first").received.volume, 0.1, 1e-15, "first order fills quota");
    check(outcome_named(run, "over_cap_second").received.volume == 0, "second order never qualifies");
    close(run.bypass_quality_volume, 0.9, 1e-12, "mixed-cause residual lands in the quality bucket");
    close(run.bypass_quota_volume, 0.0, 1e-15, "not mislabeled as quota exhaustion");
    close(run.bypass_mass, 8.1, 1e-9, "over-limit bypass mass at assay 9");
    check(outcome_named(run, "over_cap_second").note == "quality_over_cap", "second order cause");
}

void parser_accepts_the_full_order_limit_with_routes() {
    std::string source = "order-plan 1\nstep 100000\n"
                         "route recv_line receive 2 2 0\n"
                         "route bypass_line bypass 2 2 0\n"
                         "inflow 0 100000 1000 1\n";
    for (std::size_t i = 0; i < 512; ++i) {
        source += "order ord" + std::to_string(i) + " 0 100000 10 100 " + std::to_string(i % 1000) + "\n";
    }
    const auto plan = decode_order(source);
    check(plan.orders.size() == 512 && plan.routes.size() == 2,
          "512 orders plus two routes fit the parser name budget");
}

void parser_and_runner_reject_bad_contracts() {
    const std::string good = deadline_scenario;
    rejects([&] { decode_order("tracer-plan 1\n"); }, "order-plan version 1");
    rejects([&] { decode_order(good + "order alpha 0 100 1 1 1\n"); }, "duplicate identifier");
    rejects([&] {
        auto p = decode_order(good);
        p.routes.pop_back();
        compile_order_plan(p);
    }, "exactly two actual routes");
    rejects([&] {
        auto p = decode_order(good);
        p.inflow[1].begin = 999999;
        compile_order_plan(p);
    }, "contiguous from zero");
    rejects([&] {
        auto p = decode_order(good);
        p.orders[0].end = 9999999;
        compile_order_plan(p);
    }, "closes after the incoming stream ends");
    rejects([&] {
        auto p = decode_order(good);
        p.orders[0].quota_litres = 0;
        compile_order_plan(p);
    }, "maximum received volume");
    rejects([&] {
        decode_order(replace(good, "inflow 3000000 4000000 0 0",
                             "inflow 3000000 4000000 100000001 0"));
    }, "invalid inflow rate");
    rejects([&] { decode_order(std::string("# only a comment\n")); }, "missing order-plan header");
}

std::vector<std::vector<std::string>> parse_csv(const std::string& text) {
    std::vector<std::vector<std::string>> rows;
    std::istringstream input(text);
    std::string line;
    while (std::getline(input, line)) {
        std::vector<std::string> fields;
        std::size_t start = 0;
        while (true) {
            const auto comma = line.find(',', start);
            if (comma == std::string::npos) {
                fields.push_back(line.substr(start));
                break;
            }
            fields.push_back(line.substr(start, comma - start));
            start = comma + 1;
        }
        rows.push_back(std::move(fields));
    }
    return rows;
}

const std::vector<std::string>* csv_row(const std::vector<std::vector<std::string>>& rows,
                                        const std::string& first, const std::string& second) {
    for (const auto& row : rows) {
        if (row.size() >= 2 && row[0] == first && row[1] == second) {
            return &row;
        }
    }
    return nullptr;
}

void csv_bundle_carries_immutable_routing() {
    const auto plan = decode_order("order-plan 1\nstep 100000\n"
                                   "route recv_line receive 4 4 0\n"
                                   "route bypass_line bypass 4 4 0\n"
                                   "inflow 0 1000000 3000 2\n"
                                   "order a_first 0 1000000 10 1 1\n"
                                   "order b_second 0 1000000 10 100 2\n");
    const auto run = run_orders(plan);
    std::ostringstream orders, allocations, switches, inventory, balance;
    write_orders_csv(orders, plan, run);
    write_allocations_csv(allocations, plan, run);
    write_switches_csv(switches, plan, run);
    write_route_inventory_csv(inventory, plan, run);
    write_route_balance_csv(balance, plan, run);

    const auto order_rows = parse_csv(orders.str());
    const auto* alpha_row = csv_row(order_rows, "a_first", "1");
    check(alpha_row != nullptr, "orders CSV has the priority/config columns first");
    close(std::stold((*alpha_row)[6]), 1.0L, 1e-12L, "orders CSV received volume");
    close(std::stold((*alpha_row)[7]), 2.0L, 1e-10L, "orders CSV received mass");
    close(std::stold((*alpha_row)[8]), 2.0L, 1e-12L, "orders CSV assay");
    check((*alpha_row)[11] == "received" && (*alpha_row)[12] == "ok", "orders CSV status");

    const auto allocation_rows = parse_csv(allocations.str());
    bool found_final_slice = false;
    for (const auto& row : allocation_rows) {
        if (row.size() >= 10 && row[0] == "300000" && row[1] == "400000" && row[4] == "a_first" &&
            row[5] == "qualified") {
            close(std::stold(row[6]), 0.1L, 1e-12L, "CSV final quota slice volume");
            close(std::stold(row[7]), 0.2L, 1e-10L, "CSV final quota slice mass");
            found_final_slice = true;
        }
    }
    check(found_final_slice, "the split-step allocation row is serialized");

    check(switches.str().find("quota_exhausted,333333.333") != std::string::npos,
          "switch CSV carries the fractional switching instant");
    check(inventory.str().find("recv_line,receive,4,1,") != std::string::npos,
          "inventory CSV names the receive route");

    const auto balance_rows = parse_csv(balance.str());
    const auto* total = csv_row(balance_rows, "incoming_total", "stream");
    check(total != nullptr, "balance CSV has the incoming total row");
    close(std::stold((*total)[3]), 3.0L, 1e-12L, "balance total volume");
    close(std::stold((*total)[4]), 6.0L, 1e-10L, "balance total mass");
    close(std::stold((*total)[5]), 1.0L, 1e-12L, "balance share");
}

}  // namespace

int main() {
    return test::suite([] {
        async_deadlines_quality_and_priority_cascade();
        low_remaining_quota_continues_same_step();
        asynchronous_deadlines_leave_middle_to_bypass();
        quota_is_never_recomputed_across_segments();
        quality_crossing_routes_over_limit_to_bypass();
        priority_starvation_and_equal_priority_tie();
        deadline_before_arrival_is_no_material();
        single_cell_line_inventory_matches_hand_reference();
        branch_transport_feeds_switch_quality();
        decimal_quota_aligned_to_slices_has_no_phantom_rows();
        mixed_quota_and_quality_cause_is_quality_bucket();
        parser_accepts_the_full_order_limit_with_routes();
        parser_and_runner_reject_bad_contracts();
        csv_bundle_carries_immutable_routing();
    });
}
