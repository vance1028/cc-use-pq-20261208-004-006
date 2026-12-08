#pragma once
#include "delivery/ledger.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace handoff::orders {

using Time = handoff::Time;
using Rate = handoff::Rate;
using Quantity = handoff::Quantity;
using Field = handoff::Field;

constexpr Time max_order_run = 7 * 24 * 60 * 60 * ticks_per_second;
constexpr std::size_t max_order_cells = 262144;
constexpr double max_order_concentration = handoff::max_concentration;

// An order configured by the experimenter. Priority is ordered small-first:
// priority 1 is served before priority 2 at a contested time point. Equal
// priorities keep the declaration order (stable competition).
struct OrderSpec {
    std::string name;
    Time begin{};
    Time end{};
    double max_assay{};
    long double quota_litres{};
    int priority{};
};

// A storage line (the shared receiving branch or one of the two actual
// routes). The line is a full finite-volume pipe of `litres` with `cells`
// equal-volume cells and a uniform initial assay.
struct LineSpec {
    std::string name;
    std::size_t cells{};
    double litres{};
    double initial_assay{};
};

enum class RouteRole { receive, bypass };

struct RouteSpec {
    std::string name;
    RouteRole role{};
    LineSpec line;
};

// One exogenous incoming stream segment. Total flow is declared here and is
// never controlled by the orders; a zero rate is a stopped segment.
struct InflowSegment {
    Time begin{};
    Time end{};
    Rate rate{};
    double assay{};
};

struct OrderPlan {
    Time requested_step{100000};  // maximum decision/transport step, microseconds
    std::vector<OrderSpec> orders;
    std::vector<RouteSpec> routes;  // exactly one receive and one bypass
    std::optional<LineSpec> branch;   // optional shared receiving branch
    std::vector<InflowSegment> inflow;

    Time horizon() const noexcept { return inflow.empty() ? 0 : inflow.back().end; }
    std::size_t total_cells() const noexcept;
};

enum class BypassReason { none, no_active_order, quality_over_limit, quota_exhausted };

const char* bypass_reason_name(BypassReason reason);

enum class AssignmentKind { order, bypass };

struct Assignment {
    Time begin{};
    Time end{};
    AssignmentKind kind{};
    std::string destination;  // order name or route name
    std::string order;        // empty when the parcel went to bypass
    BypassReason reason{BypassReason::none};
    long double volume{};
    long double mass{};
    double assay{};
    long double order_cumulative{};  // order usage after this assignment
};

struct GateAudit {
    Time begin{};
    Time end{};
    double assay{};
    std::string order;
    int priority{};
    bool time_ok{};
    bool quality_ok{};
    bool quota_ok{};
    long double quota_before{};
    long double allocated_volume{};
    long double allocated_mass{};
    std::string outcome;
};

struct SwitchRecord {
    std::string type;  // start|inflow_boundary|order_open|order_close|
                       // route_change|quota_exhausted|end
    long double time_us{};
    std::string detail;
    long double volume{};
    long double mass{};
};

struct LineResult {
    LineSpec spec;
    std::string role;  // branch|receive|bypass
    Field field;
    double before_mass{};
    double after_mass{};
    long double in_mass{};
    long double out_mass{};
    long double routed_volume{};
    long double outlet_volume{};
    double residual() const;
};

struct OrderOutcome {
    OrderSpec spec;
    Quantity received;
    std::size_t assignments{};
    std::string status;  // received|no_material
    std::string note;    // ok|outside_window|quality_over_cap|priority_starved|no_inflow
};

struct OrderRun {
    Time horizon{};
    std::size_t steps{};
    std::vector<OrderOutcome> orders;
    std::vector<Assignment> assignments;
    std::vector<GateAudit> gates;
    std::vector<SwitchRecord> switches;
    std::vector<LineResult> lines;
    long double inflow_volume{};
    long double inflow_mass{};
    long double bypass_volume{};
    long double bypass_mass{};
    long double bypass_idle_volume{};
    long double bypass_quality_volume{};
    long double bypass_quota_volume{};
};

OrderPlan read_order_plan(std::istream& input);
OrderPlan load_order_plan(const std::filesystem::path& input);
bool looks_like_order_plan(const std::filesystem::path& input);
void compile_order_plan(const OrderPlan& plan);

OrderRun run_orders(const OrderPlan& plan);

}  // namespace handoff::orders
