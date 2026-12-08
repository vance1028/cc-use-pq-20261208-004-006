#include "delivery/ledger.hpp"

#include <cmath>
#include <stdexcept>

namespace handoff {
namespace {

void combine(Quantity& a, const Quantity& b) {
    a.volume += b.volume;
    a.mass += b.mass;
}

bool within_residual(long double residual, long double scale) {
    return std::isfinite(residual) && std::abs(residual) <= 5e-10L * scale + 1e-10L;
}

void reconcile_node(const JunctionBalance& node, const std::string& label) {
    const auto volume_scale = node.supplied.volume + node.pipe_arrivals.volume +
                              node.pipe_departures.volume + node.withdrawn.volume;
    const auto mass_scale = node.supplied.mass + node.pipe_arrivals.mass +
                            node.pipe_departures.mass + node.withdrawn.mass;
    if (!within_residual(node.volume_residual(), volume_scale)) {
        throw std::runtime_error("period volumes did not reconcile at junction " + label);
    }
    if (!within_residual(node.mass_residual(), mass_scale)) {
        throw std::runtime_error("tracer mass did not reconcile at junction " + label);
    }
}

void account_pipe(JunctionBalance& from, JunctionBalance& to, long double volume, const SegmentStock& stock) {
    auto& sent = from.pipe_departures;
    auto& received = to.pipe_arrivals;
    sent.volume += volume;
    received.volume += volume;
    sent.mass += stock.incoming;
    received.mass += stock.outgoing;
}

}

long double JunctionBalance::volume_residual() const noexcept {
    return supplied.volume + pipe_arrivals.volume - pipe_departures.volume - withdrawn.volume;
}

long double JunctionBalance::mass_residual() const noexcept {
    return supplied.mass + pipe_arrivals.mass - pipe_departures.mass - withdrawn.mass;
}

std::vector<JunctionBalance> inspect_junctions(const Plan& plan, std::size_t index,
                                               const PeriodLedger& frame) {
    const auto& period = plan.periods.at(index);
    std::vector<JunctionBalance> balances(plan.nodes.size());
    const auto elapsed = seconds(frame.end - frame.begin);
    for (std::size_t i = 0; i < period.pipe_flows.size(); ++i) {
        const auto rate = period.pipe_flows[i];
        const auto& pipe = plan.pipes[i];
        const auto& stock = frame.stocks.at(i);
        if (rate == 0 && (stock.incoming != 0 || stock.outgoing != 0)) {
            throw std::runtime_error("isolated pipe has a tracer transfer: " + pipe.name);
        }
        if (rate == 0) {
            continue;
        }
        const auto volume = static_cast<long double>(std::abs(rate)) * elapsed / 1000;
        const auto send = rate > 0 ? pipe.from : pipe.to;
        const auto receive = rate > 0 ? pipe.to : pipe.from;
        account_pipe(balances[send], balances[receive], volume, stock);
    }
    for (std::size_t i = 0; i < plan.ports.size(); ++i) {
        const auto& port = plan.ports[i];
        auto& node = balances[port.node];
        auto& target = port.kind == PortKind::supply ? node.supplied : node.withdrawn;
        combine(target, frame.ports.at(i).total);
    }
    for (std::size_t i = 0; i < balances.size(); ++i) {
        reconcile_node(balances[i], plan.nodes[i].name);
    }
    return balances;
}

}
