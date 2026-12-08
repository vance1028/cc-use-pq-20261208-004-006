#include "numerics/transport.hpp"

#include <cmath>
#include <stdexcept>

namespace handoff {
namespace {

struct Mixture {
    Rate volume{};
    long double mass{};

    void add(Rate q, double assay) {
        volume += q;
        mass += static_cast<long double>(q) * assay;
    }

    double assay() const {
        if (volume == 0) {
            return 0;
        }
        return static_cast<double>(mass / volume);
    }
};

std::size_t sending_node(const Pipe& p, Rate rate) {
    return rate > 0 ? p.from : p.to;
}

std::size_t receiving_node(const Pipe& p, Rate rate) {
    return rate > 0 ? p.to : p.from;
}

std::size_t exiting_cell(const Plan& plan, std::size_t pipe, Rate rate) {
    return rate > 0 ? plan.offsets[pipe + 1] - 1 : plan.offsets[pipe];
}

}

void route(const Plan& plan, const Period& period, const Field& field, Routing& routing) {
    std::vector<Mixture> incoming(plan.nodes.size());
    for (std::size_t i = 0; i < plan.pipes.size(); ++i) {
        const auto q = period.pipe_flows[i];
        if (q != 0) {
            incoming[receiving_node(plan.pipes[i], q)].add(std::abs(q), field[exiting_cell(plan, i, q)]);
        }
    }
    for (std::size_t i = 0; i < plan.ports.size(); ++i) {
        const auto& port = plan.ports[i];
        const auto& input = period.port_flows[i];
        if (port.kind == PortKind::supply && input.rate > 0) {
            incoming[port.node].add(input.rate, input.concentration);
        }
    }

    routing.junction_assays.resize(incoming.size());
    for (std::size_t i = 0; i < incoming.size(); ++i) {
        routing.junction_assays[i] = incoming[i].assay();
        if (!std::isfinite(routing.junction_assays[i]) || routing.junction_assays[i] < 0) {
            throw std::runtime_error("invalid mixture at " + plan.nodes[i].name);
        }
    }
    routing.pipes.resize(plan.pipes.size());
    for (std::size_t i = 0; i < plan.pipes.size(); ++i) {
        const auto q = period.pipe_flows[i];
        auto& flux = routing.pipes[i];
        flux = {};
        if (q == 0) {
            continue;
        }
        const auto rate = litres_per_second(std::abs(q));
        flux = {rate, rate * routing.junction_assays[sending_node(plan.pipes[i], q)],
                      rate * field[exiting_cell(plan, i, q)]};
    }
    routing.outlet_mass_rates.assign(plan.ports.size(), 0);
    for (std::size_t i = 0; i < plan.ports.size(); ++i) {
        const auto& port = plan.ports[i];
        if (port.kind == PortKind::outlet) {
            routing.outlet_mass_rates[i] = litres_per_second(period.port_flows[i].rate) *
                                           routing.junction_assays[port.node];
        }
    }
}

}
