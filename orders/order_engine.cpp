#include "orders/order.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace handoff::orders {
namespace {

constexpr long double volume_epsilon = 1e-18L;

// Residues from decimal quota parsing and repeated long-double subtraction
// must not fabricate phantom micro-allocations once a quota is exhausted.
// The tolerance is relative to the quantity's scale with an absolute floor
// far below any physically meaningful parcel in this tool (>= 1e-9 L).
bool depleted(long double value, long double scale) {
    const long double tolerance =
        volume_epsilon + 1e-15L * std::max({1.0L, std::abs(scale), std::abs(value)});
    return std::abs(value) <= tolerance;
}

bool same_quality(double measured, double cap) {
    const double scale = std::max(1.0, std::abs(cap));
    return std::isfinite(measured) && measured <= cap + 1e-12 * scale + 1e-12;
}

double mass_inventory(const LineSpec& spec, const Field& field) {
    long double total = 0;
    const long double cell_volume = static_cast<long double>(spec.litres) /
                                    static_cast<long double>(spec.cells);
    for (double concentration : field) {
        total += static_cast<long double>(concentration) * cell_volume;
    }
    return static_cast<double>(total);
}

// Conservative finite-volume upwind line. Volume flow is prescribed in L/s
// (double, because quota cascades can produce fractional route rates) and the
// inlet mass flux is prescribed directly so routed mass reconciles exactly.
class LineModel {
public:
    LineModel(LineSpec spec, std::string role)
        : spec_(std::move(spec)), role_(std::move(role)),
          field_(spec_.cells, spec_.initial_assay), before_mass_(mass_inventory(spec_, field_)) {}

    const LineSpec& spec() const noexcept { return spec_; }
    const std::string& role() const noexcept { return role_; }
    const Field& field() const noexcept { return field_; }
    Field release_field() { return std::move(field_); }
    double before_mass() const noexcept { return before_mass_; }
    double after_mass() const { return mass_inventory(spec_, field_); }
    long double in_mass() const noexcept { return in_mass_; }
    long double out_mass() const noexcept { return out_mass_; }
    long double routed_volume() const noexcept { return routed_volume_; }
    long double outlet_volume() const noexcept { return outlet_volume_; }

    double cfl_bound_us(double rate_litres_per_second) const {
        if (rate_litres_per_second <= 0.0) {
            return std::numeric_limits<double>::infinity();
        }
        const double cell_volume = spec_.litres / static_cast<double>(spec_.cells);
        return 0.45 * cell_volume * ticks_per_second / rate_litres_per_second;
    }

    // Advances one integer-microsecond step. Returns the integrated mass that
    // left the downstream boundary (mg).
    long double step(Time elapsed_us, double rate_l_s, long double inlet_mass_mg) {
        routed_volume_ += static_cast<long double>(rate_l_s) *
                          static_cast<long double>(elapsed_us) / ticks_per_second;
        if (elapsed_us <= 0 || rate_l_s <= 0.0) {
            return 0;
        }
        const double dt_s = static_cast<double>(elapsed_us) / ticks_per_second;
        const double cell_volume = spec_.litres / static_cast<double>(spec_.cells);
        const double inlet_mass_rate = static_cast<double>(
            inlet_mass_mg / static_cast<long double>(dt_s));
        double left_mass_rate = inlet_mass_rate;
        double outlet_mass_rate = 0.0;
        for (std::size_t i = 0; i < field_.size(); ++i) {
            const double current = field_[i];
            const double right_mass_rate = rate_l_s * current;
            if (i + 1 == field_.size()) {
                outlet_mass_rate = right_mass_rate;
            }
            const double next = current + (dt_s / cell_volume) *
                                             (left_mass_rate - right_mass_rate);
            if (!std::isfinite(next) || next < -64.0 * std::numeric_limits<double>::epsilon() *
                                                          (1.0 + current)) {
                throw std::runtime_error("nonphysical concentration in line " + spec_.name);
            }
            field_[i] = std::max(0.0, next);
            left_mass_rate = right_mass_rate;
        }
        in_mass_ += inlet_mass_mg;
        const long double step_out = static_cast<long double>(dt_s) * outlet_mass_rate;
        out_mass_ += step_out;
        outlet_volume_ += static_cast<long double>(dt_s) * rate_l_s;
        return step_out;
    }

private:
    LineSpec spec_;
    std::string role_;
    Field field_;
    double before_mass_;
    long double in_mass_{};
    long double out_mass_{};
    long double routed_volume_{};
    long double outlet_volume_{};
};

}  // namespace

double LineResult::residual() const {
    return static_cast<double>(static_cast<long double>(after_mass - before_mass) -
                               (in_mass - out_mass));
}

OrderRun run_orders(const OrderPlan& plan) {
    compile_order_plan(plan);  // idempotent validation
    OrderRun run;
    run.horizon = plan.horizon();

    std::vector<Time> events;
    events.push_back(0);
    for (const auto& segment : plan.inflow) {
        events.push_back(segment.begin);
        events.push_back(segment.end);
    }
    for (const auto& order : plan.orders) {
        events.push_back(order.begin);
        events.push_back(order.end);
    }
    std::sort(events.begin(), events.end());
    events.erase(std::unique(events.begin(), events.end()), events.end());

    run.switches.push_back({"start", 0.0L, "order delivery window start", 0, 0});
    for (const auto& segment : plan.inflow) {
        run.switches.push_back({"inflow_boundary", static_cast<long double>(segment.begin),
                                "inflow rate=" + std::to_string(segment.rate) +
                                    " mL/s assay=" + std::to_string(segment.assay),
                                0, 0});
    }
    for (const auto& order : plan.orders) {
        run.switches.push_back({"order_open", static_cast<long double>(order.begin),
                                order.name + " opens cap=" + std::to_string(order.max_assay) +
                                    " quota_L=" + std::to_string(static_cast<double>(order.quota_litres)) +
                                    " priority=" + std::to_string(order.priority),
                                0, 0});
        run.switches.push_back({"order_close", static_cast<long double>(order.end),
                                order.name + " deadline", 0, 0});
    }

    std::vector<OrderOutcome> outcomes(plan.orders.size());
    std::vector<long double> remaining(plan.orders.size());
    std::vector<long double> used(plan.orders.size(), 0);
    std::vector<long double> quality_blocked_volume(plan.orders.size(), 0);
    std::vector<bool> ever_active(plan.orders.size(), false);
    std::vector<bool> eligible_but_starved(plan.orders.size(), false);
    for (std::size_t i = 0; i < plan.orders.size(); ++i) {
        outcomes[i].spec = plan.orders[i];
        remaining[i] = plan.orders[i].quota_litres;
    }

    std::vector<std::size_t> priority_order(plan.orders.size());
    std::iota(priority_order.begin(), priority_order.end(), 0);
    std::sort(priority_order.begin(), priority_order.end(), [&](std::size_t a, std::size_t b) {
        if (plan.orders[a].priority != plan.orders[b].priority) {
            return plan.orders[a].priority < plan.orders[b].priority;
        }
        return a < b;  // declaration order breaks equal-priority ties
    });

    const RouteSpec& receive_route = *std::find_if(
        plan.routes.begin(), plan.routes.end(),
        [](const RouteSpec& route) { return route.role == RouteRole::receive; });
    const RouteSpec& bypass_route = *std::find_if(
        plan.routes.begin(), plan.routes.end(),
        [](const RouteSpec& route) { return route.role == RouteRole::bypass; });

    std::vector<LineModel> lines;
    if (plan.branch.has_value()) {
        lines.emplace_back(*plan.branch, "branch");
    }
    lines.emplace_back(receive_route.line, "receive");
    lines.emplace_back(bypass_route.line, "bypass");
    std::size_t branch_index = plan.branch.has_value() ? 0 : std::numeric_limits<std::size_t>::max();
    const std::size_t receive_index = plan.branch.has_value() ? 1 : 0;
    const std::size_t bypass_index = receive_index + 1;

    Time clock = 0;
    std::size_t segment_index = 0;
    std::string previous_signature;

    while (clock < run.horizon) {
        const auto event_it = std::upper_bound(events.begin(), events.end(), clock);
        if (event_it == events.end()) {
            throw std::logic_error("missing horizon event");
        }
        const Time next_event = *event_it;
        while (segment_index + 1 < plan.inflow.size() &&
               plan.inflow[segment_index].end <= clock) {
            ++segment_index;
        }
        const InflowSegment& segment = plan.inflow[segment_index];

        Time dt = plan.requested_step;
        dt = std::min(dt, next_event - clock);
        const double rate_l_s = static_cast<double>(segment.rate) / 1000.0;
        if (segment.rate > 0) {
            // The incoming rate is the worst case for every line: the switch
            // partitions the parcel, so no route line can carry more.
            for (auto& line : lines) {
                const double bound = line.cfl_bound_us(rate_l_s);
                if (std::isfinite(bound)) {
                    const Time cfl_step = static_cast<Time>(std::floor(bound));
                    if (cfl_step < 1) {
                        throw std::runtime_error("flow requires a time step below one microsecond in line " +
                                                 line.spec().name);
                    }
                    dt = std::min(dt, cfl_step);
                }
            }
        }
        if (dt < 1 || clock + dt > run.horizon) {
            throw std::logic_error("invalid order timeline step");
        }
        const Time step_end = clock + dt;
        ++run.steps;

        const long double parcel_volume =
            static_cast<long double>(segment.rate) * static_cast<long double>(dt) / 1000000000.0L;
        run.inflow_volume += parcel_volume;

        long double parcel_mass;
        double assay;
        if (plan.branch.has_value()) {
            const long double feed_mass = parcel_volume * static_cast<long double>(segment.assay);
            const long double switch_mass =
                lines[branch_index].step(dt, rate_l_s, feed_mass);
            parcel_mass = switch_mass;
            assay = parcel_volume > volume_epsilon
                        ? static_cast<double>(switch_mass / parcel_volume)
                        : 0.0;
        } else {
            parcel_mass = parcel_volume * static_cast<long double>(segment.assay);
            assay = segment.assay;
        }
        run.inflow_mass += parcel_mass;

        long double receive_volume = 0, receive_mass = 0;
        long double bypass_volume = 0, bypass_mass = 0;
        std::vector<Assignment> step_assignments;
        std::vector<GateAudit> step_gates;
        std::string signature;

        if (!depleted(parcel_volume, parcel_volume)) {
            long double remaining_volume = parcel_volume;
            long double remaining_mass = parcel_mass;
            long double cursor_us = static_cast<long double>(clock);
            const long double incoming_rate_l_s =
                static_cast<long double>(segment.rate) / 1000.0L;

            std::size_t active_count = 0;
            std::size_t eligible_count = 0;
            std::size_t quality_blocked_with_room = 0;

            for (std::size_t oi : priority_order) {
                const OrderSpec& order = plan.orders[oi];
                const bool time_ok = order.begin <= clock && clock < order.end;
                const bool quality_ok = same_quality(assay, order.max_assay);
                const bool quota_ok = !depleted(remaining[oi], order.quota_litres);
                if (time_ok) {
                    ++active_count;
                    ever_active[oi] = true;
                    if (quality_ok && quota_ok) {
                        ++eligible_count;
                    } else if (quota_ok && !quality_ok) {
                        ++quality_blocked_with_room;
                    }
                    if (!quality_ok) {
                        quality_blocked_volume[oi] += parcel_volume;
                    }
                }
                GateAudit gate;
                gate.begin = clock;
                gate.end = step_end;
                gate.assay = assay;
                gate.order = order.name;
                gate.priority = order.priority;
                gate.time_ok = time_ok;
                gate.quality_ok = quality_ok;
                gate.quota_ok = quota_ok;
                gate.quota_before = remaining[oi];

                if (time_ok && quality_ok && quota_ok && !depleted(remaining_volume, parcel_volume)) {
                    const long double take_volume =
                        std::min(remaining_volume, remaining[oi]);
                    const long double take_mass =
                        parcel_mass * take_volume / parcel_volume;
                    gate.allocated_volume = take_volume;
                    gate.allocated_mass = take_mass;
                    gate.outcome = "received";

                    Assignment assignment;
                    assignment.begin = clock;
                    assignment.end = step_end;
                    assignment.kind = AssignmentKind::order;
                    assignment.destination = order.name;
                    assignment.order = order.name;
                    assignment.reason = BypassReason::none;
                    assignment.volume = take_volume;
                    assignment.mass = take_mass;
                    assignment.assay = assay;
                    used[oi] += take_volume;
                    remaining[oi] = plan.orders[oi].quota_litres - used[oi];
                    assignment.order_cumulative = used[oi];
                    step_assignments.push_back(assignment);
                    run.assignments.push_back(assignment);
                    outcomes[oi].received.volume += take_volume;
                    outcomes[oi].received.mass += take_mass;
                    ++outcomes[oi].assignments;
                    receive_volume += take_volume;
                    receive_mass += take_mass;

                    const long double slice_us =
                        incoming_rate_l_s > 0
                            ? take_volume / incoming_rate_l_s * ticks_per_second
                            : 0;
                    cursor_us += slice_us;
                    if (depleted(remaining[oi], order.quota_litres)) {
                        remaining[oi] = 0;
                        run.switches.push_back({
                            "quota_exhausted", cursor_us,
                            order.name + " reached maximum volume " +
                                std::to_string(static_cast<double>(order.quota_litres)) + " L",
                            take_volume, take_mass});
                    }
                    remaining_volume -= take_volume;
                    remaining_mass -= take_mass;
                    signature += "order:" + order.name + ";";
                } else {
                    std::string outcome;
                    if (!time_ok) {
                        outcome = "skipped_closed";
                    } else if (!quality_ok) {
                        outcome = "skipped_quality";
                    } else if (!quota_ok) {
                        outcome = "skipped_quota_full";
                    } else {
                        outcome = "starved";
                        eligible_but_starved[oi] = true;
                    }
                    gate.outcome = outcome;
                }
                step_gates.push_back(gate);
            }

            if (!depleted(remaining_volume, parcel_volume)) {
                BypassReason reason;
                if (active_count == 0) {
                    reason = BypassReason::no_active_order;
                } else if (eligible_count == 0 && quality_blocked_with_room > 0) {
                    // Every in-window order that still has quota room fails the
                    // quality cap; a quota-full order elsewhere cannot take it.
                    reason = BypassReason::quality_over_limit;
                } else {
                    reason = BypassReason::quota_exhausted;
                }
                Assignment bypass;
                bypass.begin = clock;
                bypass.end = step_end;
                bypass.kind = AssignmentKind::bypass;
                bypass.destination = bypass_route.name;
                bypass.reason = reason;
                bypass.volume = remaining_volume;
                bypass.mass = remaining_mass;
                bypass.assay = assay;
                step_assignments.push_back(bypass);
                run.assignments.push_back(bypass);
                bypass_volume += remaining_volume;
                bypass_mass += remaining_mass;
                run.bypass_volume += remaining_volume;
                run.bypass_mass += remaining_mass;
                if (reason == BypassReason::no_active_order) {
                    run.bypass_idle_volume += remaining_volume;
                } else if (reason == BypassReason::quality_over_limit) {
                    run.bypass_quality_volume += remaining_volume;
                } else {
                    run.bypass_quota_volume += remaining_volume;
                }
                signature += "bypass:" + std::string(bypass_reason_name(reason)) + ";";
            }
            run.gates.insert(run.gates.end(), step_gates.begin(), step_gates.end());

            if (!signature.empty() && signature != previous_signature) {
                if (!previous_signature.empty()) {
                    run.switches.push_back({"route_change", static_cast<long double>(clock),
                                            "routing signature changed to " + signature, 0, 0});
                }
                previous_signature = signature;
            }
        }

        // Feed the two actual route lines with exactly the parcels attributed
        // to them for this step.
        const double receive_rate =
            receive_volume > 0 ? static_cast<double>(receive_volume) / (static_cast<double>(dt) /
                                                                         ticks_per_second)
                               : 0.0;
        lines[receive_index].step(dt, receive_rate, receive_mass);
        const double bypass_rate =
            bypass_volume > 0 ? static_cast<double>(bypass_volume) / (static_cast<double>(dt) /
                                                                     ticks_per_second)
                             : 0.0;
        lines[bypass_index].step(dt, bypass_rate, bypass_mass);

        clock = step_end;
    }

    run.switches.push_back({"end", static_cast<long double>(run.horizon),
                            "order delivery window end", 0, 0});
    std::stable_sort(run.switches.begin(), run.switches.end(),
                     [](const SwitchRecord& a, const SwitchRecord& b) {
                         return a.time_us < b.time_us;
                     });

    for (std::size_t i = 0; i < plan.orders.size(); ++i) {
        auto& outcome = outcomes[i];
        if (outcome.received.volume > 0) {
            outcome.status = "received";
            outcome.note = "ok";
        } else {
            outcome.status = "no_material";
            if (!ever_active[i]) {
                outcome.note = "outside_window";
            } else if (eligible_but_starved[i]) {
                outcome.note = "priority_starved";
            } else if (!depleted(quality_blocked_volume[i], quality_blocked_volume[i])) {
                outcome.note = "quality_over_cap";
            } else {
                outcome.note = "no_inflow";
            }
        }
        run.orders.push_back(std::move(outcome));
    }

    for (std::size_t i = 0; i < lines.size(); ++i) {
        LineResult result;
        result.spec = lines[i].spec();
        result.role = lines[i].role();
        result.before_mass = lines[i].before_mass();
        result.after_mass = lines[i].after_mass();
        result.field = lines[i].release_field();
        result.in_mass = lines[i].in_mass();
        result.out_mass = lines[i].out_mass();
        result.routed_volume = lines[i].routed_volume();
        result.outlet_volume = lines[i].outlet_volume();
        if (std::abs(result.residual()) > 1e-10 * (result.before_mass + result.after_mass +
                                                    static_cast<double>(result.in_mass + result.out_mass) + 1.0)) {
            throw std::runtime_error("line inventory did not reconcile: " + result.spec.name +
                                     " residual=" + std::to_string(result.residual()) +
                                     " before=" + std::to_string(result.before_mass) +
                                     " after=" + std::to_string(result.after_mass) +
                                     " in=" + std::to_string(static_cast<double>(result.in_mass)) +
                                     " out=" + std::to_string(static_cast<double>(result.out_mass)));
        }
        run.lines.push_back(std::move(result));
    }

    long double assigned_volume = 0, assigned_mass = 0;
    for (const auto& assignment : run.assignments) {
        assigned_volume += assignment.volume;
        assigned_mass += assignment.mass;
    }
    if (std::abs(assigned_volume - run.inflow_volume) >
        1e-12L * std::max(run.inflow_volume, 1.0L) ||
        std::abs(assigned_mass - run.inflow_mass) >
            1e-10L * std::max(run.inflow_mass, 1.0L)) {
        throw std::runtime_error("order routing did not conserve the incoming stream");
    }
    return run;
}

}  // namespace handoff::orders
