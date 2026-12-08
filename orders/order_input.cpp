#include "orders/order.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <locale>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace handoff::orders {
namespace {

constexpr std::size_t max_records = 512;
constexpr Rate max_inflow_rate = 100000000;

bool finite_in(double value, double lower, double upper) {
    return std::isfinite(value) && value >= lower && value <= upper;
}

class Line {
public:
    explicit Line(std::string text) : stream_(std::move(text)) {
        stream_.imbue(std::locale::classic());
    }

    std::string word(const char* label) {
        std::string value;
        if (!(stream_ >> value)) {
            throw std::runtime_error(std::string("missing ") + label);
        }
        return value;
    }

    template<typename T>
    T integer(const char* label) {
        const auto value = word(label);
        T result{};
        const auto first = value.data();
        const auto last = first + value.size();
        const auto parsed = std::from_chars(first, last, result);
        if (parsed.ec != std::errc{} || parsed.ptr != last) {
            throw std::runtime_error(std::string("invalid integer for ") + label + ": " + value);
        }
        return result;
    }

    double number(const char* label) {
        const auto value = word(label);
        std::istringstream parser(value);
        parser.imbue(std::locale::classic());
        double result{};
        if (!(parser >> result) || !parser.eof() || !std::isfinite(result)) {
            throw std::runtime_error(std::string("invalid number for ") + label + ": " + value);
        }
        return result;
    }

    long double number_long_double(const char* label) {
        const auto value = word(label);
        std::istringstream parser(value);
        parser.imbue(std::locale::classic());
        long double result{};
        if (!(parser >> result) || !parser.eof() || !std::isfinite(result)) {
            throw std::runtime_error(std::string("invalid number for ") + label + ": " + value);
        }
        return result;
    }

    bool done() { return (stream_ >> std::ws).eof(); }

private:
    std::istringstream stream_;
};

class Names {
public:
    void add(const std::string& name) {
        if (name.empty() || name.size() > 48 ||
            name.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-") !=
                std::string::npos ||
            !keys_.insert(name).second) {
            throw std::runtime_error("invalid or duplicate identifier: " + name);
        }
        if (keys_.size() > 4096) {
            throw std::runtime_error("too many named declarations");
        }
    }

private:
    std::set<std::string> keys_;
};

RouteRole parse_role(const std::string& token) {
    if (token == "receive") {
        return RouteRole::receive;
    }
    if (token == "bypass") {
        return RouteRole::bypass;
    }
    throw std::runtime_error("route role must be receive or bypass: " + token);
}

void validate_line(const LineSpec& line, const std::string& context) {
    if (line.cells == 0 || line.cells > max_order_cells) {
        throw std::runtime_error("invalid cell count in " + context + ": " + line.name);
    }
    if (!finite_in(line.litres, 0.001, 1e9) ||
        !finite_in(line.initial_assay, 0.0, max_order_concentration)) {
        throw std::runtime_error("invalid line properties in " + context + ": " + line.name);
    }
}

class OrderPlanReader {
public:
    void row(Line& line) {
        if (line.done()) {
            return;
        }
        const auto kind = line.word("record type");
        if (!header_seen_) {
            if (kind != "order-plan" || line.integer<int>("version") != 1) {
                throw std::runtime_error("expected order-plan version 1");
            }
            if (!line.done()) {
                throw std::runtime_error("unexpected extra field");
            }
            header_seen_ = true;
            return;
        }
        if (kind == "step") {
            if (seen_step_) {
                throw std::runtime_error("duplicate step declaration");
            }
            plan_.requested_step = line.integer<Time>("step microseconds");
            seen_step_ = true;
        } else if (kind == "branch") {
            if (plan_.branch.has_value()) {
                throw std::runtime_error("duplicate branch declaration");
            }
            LineSpec branch;
            branch.name = line.word("branch name");
            branch.cells = line.integer<std::size_t>("cell count");
            branch.litres = line.number("volume litres");
            branch.initial_assay = line.number("initial concentration");
            names_.add(branch.name);
            validate_line(branch, "branch");
            plan_.branch = std::move(branch);
        } else if (kind == "route") {
            RouteSpec route;
            route.name = line.word("route name");
            route.role = parse_role(line.word("route role"));
            route.line.name = route.name;
            route.line.cells = line.integer<std::size_t>("cell count");
            route.line.litres = line.number("volume litres");
            route.line.initial_assay = line.number("initial concentration");
            names_.add(route.name);
            validate_line(route.line, "route");
            plan_.routes.push_back(std::move(route));
        } else if (kind == "inflow") {
            InflowSegment segment;
            segment.begin = line.integer<Time>("begin microseconds");
            segment.end = line.integer<Time>("end microseconds");
            segment.rate = line.integer<Rate>("flow mL/s");
            segment.assay = line.number("assay mg/L");
            plan_.inflow.push_back(segment);
        } else if (kind == "order") {
            OrderSpec order;
            order.name = line.word("order name");
            order.begin = line.integer<Time>("receive start");
            order.end = line.integer<Time>("receive end");
            order.max_assay = line.number("quality cap mg/L");
            order.quota_litres = line.number_long_double("maximum volume litres");
            order.priority = line.integer<int>("priority");
            names_.add(order.name);
            plan_.orders.push_back(std::move(order));
        } else {
            throw std::runtime_error("unexpected record: " + kind);
        }
        if (!line.done()) {
            throw std::runtime_error("unexpected extra field");
        }
    }

    OrderPlan finish() {
        if (!header_seen_) {
            throw std::runtime_error("missing order-plan header");
        }
        compile_order_plan(plan_);
        return std::move(plan_);
    }

private:
    bool header_seen_{};
    bool seen_step_{};
    OrderPlan plan_;
    Names names_;
};

}  // namespace

const char* bypass_reason_name(BypassReason reason) {
    switch (reason) {
    case BypassReason::none: return "none";
    case BypassReason::no_active_order: return "no_active_order";
    case BypassReason::quality_over_limit: return "quality_over_limit";
    case BypassReason::quota_exhausted: return "quota_exhausted";
    }
    throw std::logic_error("unknown bypass reason");
}

std::size_t OrderPlan::total_cells() const noexcept {
    std::size_t total = 0;
    if (branch.has_value()) {
        total += branch->cells;
    }
    for (const auto& route : routes) {
        total += route.line.cells;
    }
    return total;
}

void compile_order_plan(const OrderPlan& plan) {
    if (plan.requested_step <= 0 || plan.requested_step > max_order_run) {
        throw std::runtime_error("invalid requested step");
    }
    if (plan.orders.empty() || plan.orders.size() > max_records) {
        throw std::runtime_error("order plan requires between 1 and 512 orders");
    }
    if (plan.routes.size() != 2) {
        throw std::runtime_error("order plan requires exactly two actual routes");
    }
    bool has_receive = false, has_bypass = false;
    std::set<std::string> names;
    auto reserve_name = [&](const std::string& name) {
        if (name.empty() || name.size() > 48 ||
            name.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-") !=
                std::string::npos ||
            !names.insert(name).second) {
            throw std::runtime_error("invalid or duplicate identifier: " + name);
        }
    };
    for (const auto& route : plan.routes) {
        reserve_name(route.name);
        if (route.role == RouteRole::receive) {
            if (has_receive) {
                throw std::runtime_error("duplicate receive route");
            }
            has_receive = true;
        } else {
            if (has_bypass) {
                throw std::runtime_error("duplicate bypass route");
            }
            has_bypass = true;
        }
        validate_line(route.line, "route");
    }
    if (!has_receive || !has_bypass) {
        throw std::runtime_error("routes must include one receive and one bypass path");
    }
    if (plan.branch.has_value()) {
        reserve_name(plan.branch->name);
        validate_line(*plan.branch, "branch");
    }
    for (const auto& order : plan.orders) {
        reserve_name(order.name);
        if (order.begin < 0 || order.end <= order.begin || order.end > max_order_run) {
            throw std::runtime_error("invalid receive interval for order " + order.name);
        }
        if (!finite_in(order.max_assay, 0.0, max_order_concentration)) {
            throw std::runtime_error("invalid quality cap for order " + order.name);
        }
        if (!std::isfinite(order.quota_litres) || order.quota_litres <= 0 ||
            order.quota_litres > 1e12L) {
            throw std::runtime_error("invalid maximum received volume for order " + order.name);
        }
        if (order.priority < -1000000 || order.priority > 1000000) {
            throw std::runtime_error("priority out of supported range for order " + order.name);
        }
    }
    if (plan.inflow.empty()) {
        throw std::runtime_error("order plan requires at least one inflow segment");
    }
    Time expected_begin = 0;
    for (const auto& segment : plan.inflow) {
        if (segment.begin != expected_begin || segment.end <= segment.begin ||
            segment.end > max_order_run) {
            throw std::runtime_error("inflow segments must be contiguous from zero");
        }
        if (segment.rate < 0 || segment.rate > max_inflow_rate ||
            !finite_in(segment.assay, 0.0, max_order_concentration)) {
            throw std::runtime_error("invalid inflow rate or assay");
        }
        expected_begin = segment.end;
    }
    const Time horizon = plan.horizon();
    for (const auto& order : plan.orders) {
        if (order.end > horizon) {
            throw std::runtime_error("order " + order.name + " closes after the incoming stream ends");
        }
    }
    if (plan.total_cells() > 3 * max_order_cells) {
        throw std::runtime_error("order grid exceeds the supported cell total");
    }
}

OrderPlan read_order_plan(std::istream& input) {
    constexpr std::size_t max_bytes = 16 * 1024 * 1024;
    constexpr std::size_t max_row = 1024;
    OrderPlanReader reader;
    std::array<char, max_row + 2> bytes{};
    std::size_t cursor = 0;
    for (std::size_t line_number = 1; input.getline(bytes.data(), bytes.size()); ++line_number) {
        const auto count = static_cast<std::size_t>(input.gcount());
        const auto length = input.eof() ? count : count - 1;
        cursor += count;
        std::string row(bytes.data(), length);
        if (cursor > max_bytes || length > max_row || row.find('\0') != std::string::npos) {
            throw std::runtime_error("order plan input exceeds record limits or contains NUL");
        }
        auto comment = row.find('#');
        if (comment != std::string::npos) {
            row.resize(comment);
        }
        try {
            Line line(std::move(row));
            reader.row(line);
        } catch (const std::runtime_error& error) {
            throw std::runtime_error("line " + std::to_string(line_number) + ": " + error.what());
        }
    }
    if (input.bad() || !input.eof()) {
        throw std::runtime_error("cannot read complete order plan: record limits or I/O error");
    }
    return reader.finish();
}

OrderPlan load_order_plan(const std::filesystem::path& input) {
    std::ifstream in(input, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open order plan: " + input.string());
    }
    return read_order_plan(in);
}

bool looks_like_order_plan(const std::filesystem::path& input) {
    std::ifstream in(input, std::ios::binary);
    if (!in) {
        return false;
    }
    std::string row;
    while (std::getline(in, row)) {
        if (const auto hash = row.find('#'); hash != std::string::npos) {
            row.resize(hash);
        }
        const auto first = row.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) {
            continue;
        }
        return row.compare(first, 10, "order-plan") == 0 &&
               (row.size() == first + 10 || row[first + 10] == ' ' ||
                row[first + 10] == '\t');
    }
    return false;
}

}  // namespace handoff::orders
