#include "numerics/transport.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace handoff {
namespace {

double slope(double a, double b, double c) {
    const auto left = b - a;
    const auto right = c - b;
    if (left > 0 && right > 0) {
        return std::min(left, right);
    }
    if (left < 0 && right < 0) {
        return std::max(left, right);
    }
    return 0;
}

class FlowOrder {
public:
    FlowOrder(std::size_t begin, std::size_t end, bool forward)
        : begin_(begin), end_(end), forward_(forward) {}

    std::size_t index(std::size_t order) const {
        return forward_ ? begin_ + order : end_ - 1 - order;
    }

    std::size_t size() const { return end_ - begin_; }

private:
    std::size_t begin_, end_;
    bool forward_;
};

void step_pipe(const Pipe& pipe, const FlowOrder order, const PipeFlux flux,
               double elapsed, const Field& before, Field& after) {
    if (flux.rate == 0) {
        for (std::size_t i = 0; i < order.size(); ++i) {
            const auto id = order.index(i);
            after[id] = before[id];
        }
        return;
    }
    const double coefficient = elapsed / pipe.cell_volume();
    double incoming = flux.entering;
    for (std::size_t position = 0; position < order.size(); ++position) {
        const auto id = order.index(position);
        const auto current = before[id];
        double outgoing = flux.rate * current;
        if (position > 0 && position + 1 < order.size()) {
            outgoing += 0.5 * flux.rate *
                        slope(before[order.index(position - 1)], current, before[order.index(position + 1)]);
        }
        if (position + 1 == order.size()) {
            outgoing = flux.leaving;
        }
        auto next = current + coefficient * (incoming - outgoing);
        if (!std::isfinite(next) || next < -64 * std::numeric_limits<double>::epsilon() * (1 + current)) {
            throw std::runtime_error("nonphysical concentration in " + pipe.name);
        }
        after[id] = std::max(0.0, next);
        incoming = outgoing;
    }
}

double average_entire_step(double first, double second, double dt) {
    return (first + second) * (0.5 * dt);
}

}

Transport::Transport(const Plan& plan)
    : plan_(plan), stage_one_(plan.cell_count()), stage_two_(plan.cell_count()) {
    integral_.port_volume.resize(plan.ports.size());
    integral_.port_mass.resize(plan.ports.size());
    integral_.pipe_in.resize(plan.pipes.size());
    integral_.pipe_out.resize(plan.pipes.size());
}

void Transport::euler(const Period& period, Time elapsed, const Field& before,
                      Field& after, Routing& routing) {
    route(plan_, period, before, routing);
    for (std::size_t i = 0; i < plan_.pipes.size(); ++i) {
        const FlowOrder order(plan_.offsets[i], plan_.offsets[i + 1], period.pipe_flows[i] >= 0);
        step_pipe(plan_.pipes[i], order, routing.pipes[i], seconds(elapsed), before, after);
    }
}

const FluxIntegral& Transport::advance(const Period& period, Time elapsed, Field& field) {
    if (field.size() != plan_.cell_count() || elapsed < 1 || elapsed > period.max_step) {
        throw std::logic_error("field size or step violates the compiled transport plan");
    }
    euler(period, elapsed, field, stage_one_, first_);
    euler(period, elapsed, stage_one_, stage_two_, second_);
    const auto dt = seconds(elapsed);
    for (std::size_t i = 0; i < plan_.ports.size(); ++i) {
        const auto& flow = period.port_flows[i];
        const auto volume = litres_per_second(flow.rate) * dt;
        integral_.port_volume[i] = volume;
        if (plan_.ports[i].kind == PortKind::supply) {
            integral_.port_mass[i] = volume * flow.concentration;
        } else {
            integral_.port_mass[i] = average_entire_step(first_.outlet_mass_rates[i],
                                                         second_.outlet_mass_rates[i], dt);
        }
    }
    for (std::size_t i = 0; i < plan_.pipes.size(); ++i) {
        integral_.pipe_in[i] = average_entire_step(first_.pipes[i].entering, second_.pipes[i].entering, dt);
        integral_.pipe_out[i] = average_entire_step(first_.pipes[i].leaving, second_.pipes[i].leaving, dt);
    }
    for (std::size_t i = 0; i < field.size(); ++i) {
        field[i] = 0.5 * (field[i] + stage_two_[i]);
    }
    return integral_;
}

}
