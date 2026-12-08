#include "network/model.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>

namespace handoff {
namespace {

constexpr Time max_run = 7 * 24 * 60 * 60 * ticks_per_second;
constexpr Rate max_rate = 100000000;
constexpr std::uint64_t max_updates = 300000000;
constexpr std::size_t max_records = 512;
constexpr std::size_t max_windows = 4096;

bool in_range(double value, double lower, double upper) {
    return std::isfinite(value) && value >= lower && value <= upper;
}

template<typename Records>
void check_names(const Records& records) {
    std::set<std::string> names;
    for (const auto& record : records) {
        const auto& name = record.name;
        if (name.empty() || name.size() > 48 || name.find_first_not_of(
            "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-") != std::string::npos ||
            !names.insert(name).second) {
            throw std::runtime_error("invalid or duplicate identifier: " + name);
        }
    }
}

void geometry(Plan& p) {
    p.offsets.clear();
    p.offsets.push_back(0);
    for (const auto& pipe : p.pipes) {
        if (pipe.from >= p.nodes.size() || pipe.to >= p.nodes.size() || pipe.from == pipe.to ||
            pipe.cells == 0 || pipe.cells > max_cells - p.offsets.back()) {
            throw std::runtime_error("invalid pipe endpoints or cell count: " + pipe.name);
        }
        if (!in_range(pipe.length, 0.001, 1e6) || !in_range(pipe.litres, 0.001, 1e9) ||
            !in_range(pipe.initial, 0, max_concentration)) {
            throw std::runtime_error("invalid pipe properties: " + pipe.name);
        }
        p.offsets.push_back(p.offsets.back() + pipe.cells);
    }
    for (const auto& port : p.ports) {
        if (port.node >= p.nodes.size() || (port.kind != PortKind::supply && port.kind != PortKind::outlet)) {
            throw std::runtime_error("invalid terminal port: " + port.name);
        }
    }
}

void seed_ranges(const Plan& p) {
    if (p.seeds.size() > max_windows) {
        throw std::runtime_error("too many initial concentration ranges");
    }
    std::vector<bool> occupied(p.cell_count());
    for (const auto& seed : p.seeds) {
        if (seed.pipe >= p.pipes.size() || seed.first >= seed.limit ||
            seed.limit > p.pipes[seed.pipe].cells ||
            !in_range(seed.assay, 0, max_concentration)) {
            throw std::runtime_error("invalid initial concentration range");
        }
        const auto start = p.offsets[seed.pipe];
        for (auto cell = seed.first; cell < seed.limit; ++cell) {
            if (occupied[start + cell]) {
                throw std::runtime_error("overlapping initial concentration ranges in " + p.pipes[seed.pipe].name);
            }
            occupied[start + cell] = true;
        }
    }
}

Time admissible_step(const Pipe& pipe, Rate rate, Time current) {
    if (rate == 0) {
        return current;
    }
    const long double bound = 0.45L * pipe.cell_volume() * ticks_per_second / std::abs(litres_per_second(rate));
    return bound < current ? static_cast<Time>(std::floor(bound)) : current;
}

void compile_period(const Plan& p, Period& period) {
    if (period.pipe_flows.size() != p.pipes.size() || period.port_flows.size() != p.ports.size()) {
        throw std::runtime_error("incomplete rate assignments: " + period.name);
    }
    std::vector<Rate> excess(p.nodes.size());
    auto step = p.requested_step;
    for (std::size_t i = 0; i < p.pipes.size(); ++i) {
        const auto q = period.pipe_flows[i];
        const auto& pipe = p.pipes[i];
        if (q < -max_rate || q > max_rate) {
            throw std::runtime_error("pipe flow outside supported range: " + pipe.name);
        }
        excess[pipe.from] -= q;
        excess[pipe.to] += q;
        step = admissible_step(pipe, q, step);
    }
    for (std::size_t i = 0; i < p.ports.size(); ++i) {
        const auto& port = p.ports[i];
        const auto& flow = period.port_flows[i];
        if (flow.rate < 0 || flow.rate > max_rate || !in_range(flow.concentration, 0, max_concentration) ||
            (port.kind == PortKind::outlet && flow.concentration != 0)) {
            throw std::runtime_error("invalid terminal rate or assay: " + port.name);
        }
        excess[port.node] += port.kind == PortKind::supply ? flow.rate : -flow.rate;
    }
    for (std::size_t i = 0; i < excess.size(); ++i) {
        if (excess[i] != 0) {
            throw std::runtime_error("volume imbalance at " + p.nodes[i].name + " in " + period.name);
        }
    }
    if (step == 0) {
        throw std::runtime_error("flow requires a time step below one microsecond: " + period.name);
    }
    period.max_step = step;
}

void calendar(Plan& p) {
    Time clock = 0;
    std::uint64_t updates = 0;
    p.period_ends.clear();
    for (auto& period : p.periods) {
        if (period.duration <= 0 || period.duration > max_run - clock) {
            throw std::runtime_error("invalid period duration: " + period.name);
        }
        compile_period(p, period);
        clock += period.duration;
        p.period_ends.push_back(clock);
        updates += static_cast<std::uint64_t>((period.duration + period.max_step - 1) / period.max_step);
    }
    updates += 2 * p.windows.size();
    if (updates > max_updates / p.cell_count()) {
        throw std::runtime_error("planned cell-step budget exceeded");
    }
}

void event_index(Plan& p) {
    std::vector<std::vector<std::size_t>> by_port(p.ports.size());
    std::map<Time, Event> events;
    for (std::size_t id = 0; id < p.windows.size(); ++id) {
        const auto& win = p.windows[id];
        if (win.port >= p.ports.size() || p.ports[win.port].kind != PortKind::outlet ||
            win.begin < 0 || win.end <= win.begin || win.end > p.duration() ||
            !in_range(win.minimum_volume, 0, 1e12) ||
            !in_range(win.maximum_assay, 0, max_concentration)) {
            throw std::runtime_error("invalid collection window: " + win.name);
        }
        by_port[win.port].push_back(id);
        events[win.begin].opening.push_back(id);
        events[win.end].closing.push_back(id);
    }
    for (auto& ids : by_port) {
        const auto earlier = [&](std::size_t a, std::size_t b) { return p.windows[a].begin < p.windows[b].begin; };
        std::sort(ids.begin(), ids.end(), earlier);
        for (std::size_t i = 1; i < ids.size(); ++i) {
            if (p.windows[ids[i - 1]].end > p.windows[ids[i]].begin) {
                throw std::runtime_error("overlapping collection windows at " + p.ports[p.windows[ids[i]].port].name);
            }
        }
    }
    p.events.clear();
    for (auto& [at, event] : events) {
        event.at = at;
        p.events.push_back(std::move(event));
    }
}

}

double seconds(Time duration) noexcept {
    return static_cast<double>(duration) / ticks_per_second;
}

double litres_per_second(Rate rate) noexcept {
    return static_cast<double>(rate) / 1000;
}

long double planned_volume(const Plan& plan, const Window& window) {
    long double volume = 0;
    Time elapsed = 0;
    for (std::size_t i = 0; i < plan.periods.size() && elapsed < window.end; ++i) {
        const auto next = plan.period_ends[i];
        const auto first = std::max(elapsed, window.begin);
        const auto last = std::min(next, window.end);
        if (last > first) {
            const auto rate = plan.periods[i].port_flows.at(window.port).rate;
            volume += static_cast<long double>(rate) * (last - first) / (1000.L * ticks_per_second);
        }
        elapsed = next;
    }
    return volume;
}

void compile(Plan& plan) {
    if (plan.requested_step <= 0 || plan.requested_step > max_run ||
        plan.nodes.empty() || plan.pipes.empty() || plan.periods.empty() ||
        plan.nodes.size() > max_records || plan.pipes.size() > max_records ||
        plan.ports.size() > max_records || plan.periods.size() > max_records ||
        plan.windows.size() > max_windows) {
        throw std::runtime_error("invalid plan limits or missing topology");
    }
    check_names(plan.nodes);
    check_names(plan.pipes);
    check_names(plan.ports);
    check_names(plan.periods);
    check_names(plan.windows);
    geometry(plan);
    seed_ranges(plan);
    calendar(plan);
    event_index(plan);
}

}
