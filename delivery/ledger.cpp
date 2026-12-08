#include "delivery/ledger.hpp"

#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace handoff {
namespace {

constexpr std::size_t empty = std::numeric_limits<std::size_t>::max();

bool close(long double value, long double expected, long double magnitude) {
    return std::isfinite(value) && std::isfinite(expected) &&
           std::abs(value - expected) <= 5e-10L * magnitude + 1e-10L;
}

void ensure(double value) {
    if (!std::isfinite(value) || value < 0) {
        throw std::runtime_error("invalid conserved transfer");
    }
}

Decision classify(const Window& window, const Quantity& delivered) {
    if (delivered.volume == 0) {
        return Decision::no_volume;
    }
    if (delivered.volume + 1e-12L * window.minimum_volume < window.minimum_volume) {
        return Decision::insufficient;
    }
    const long double limit = delivered.volume * window.maximum_assay;
    if (delivered.mass > limit + 1e-12L * limit) {
        return Decision::exceeds;
    }
    return Decision::accepted;
}

void verify_port(const PortBalance& terminal, const Port& port) {
    if (!close(terminal.total.mass, terminal.booked.mass + terminal.unmanaged.mass,
               terminal.total.mass) ||
        !close(terminal.total.volume, terminal.booked.volume + terminal.unmanaged.volume,
               terminal.total.volume)) {
        throw std::runtime_error("outlet window partition did not reconcile: " + port.name);
    }
}

void verify_schedule(const PortBalance& terminal, const Port& port, const PortFlow& scheduled,
                     Time elapsed) {
    const auto expected_volume = static_cast<long double>(scheduled.rate) * elapsed /
                                 (1000.0L * ticks_per_second);
    if (!close(terminal.total.volume, expected_volume, expected_volume)) {
        throw std::runtime_error("terminal volume differs from plan: " + port.name);
    }
    if (port.kind == PortKind::supply) {
        const auto expected_mass = expected_volume * scheduled.concentration;
        if (!close(terminal.total.mass, expected_mass, expected_mass)) {
            throw std::runtime_error("supplied tracer differs from plan: " + port.name);
        }
        return;
    }
    verify_port(terminal, port);
}

void verify_stock(const SegmentStock& stock, const Pipe& pipe) {
    const auto magnitude = stock.before + stock.after + stock.incoming + stock.outgoing;
    if (!close(stock.residual(), 0, magnitude)) {
        throw std::runtime_error("tracer mass imbalance in pipe " + pipe.name);
    }
}

}

Quantity& Quantity::add(double litres, double milligrams) {
    volume += litres;
    mass += milligrams;
    return *this;
}

double Quantity::assay() const {
    if (volume <= 0) {
        throw std::logic_error("no assay for zero volume");
    }
    return static_cast<double>(mass / volume);
}

const char* decision_name(Decision value) {
    switch (value) {
    case Decision::no_volume: return "no_volume";
    case Decision::insufficient: return "insufficient";
    case Decision::exceeds: return "above_limit";
    case Decision::accepted: return "accepted";
    }
    throw std::logic_error("unknown receipt decision");
}

double SegmentStock::residual() const {
    return static_cast<double>((static_cast<long double>(after) - before) - (incoming - outgoing));
}

Ledger::Ledger(const Plan& plan)
    : plan_(plan), receipts_(plan.windows.size()), active_(plan.ports.size(), empty),
      closed_(plan.windows.size(), false) {
    history_.reserve(plan.periods.size());
}

void Ledger::events(const Event& event) {
    if (in_period_ ? event.at != open_.end : event.at != (history_.empty() ? 0 : history_.back().end)) {
        throw std::logic_error("collection event does not match ledger time");
    }
    for (const auto id : event.closing) {
        const auto& window = plan_.windows.at(id);
        if (active_[window.port] != id || closed_[id]) {
            throw std::logic_error("cannot close inactive collection window");
        }
        auto& receipt = receipts_[id];
        receipt.decision = classify(window, receipt.delivered);
        closed_[id] = true;
        active_[window.port] = empty;
    }
    for (const auto id : event.opening) {
        const auto& window = plan_.windows.at(id);
        if (active_[window.port] != empty || closed_[id]) {
            throw std::logic_error("cannot open overlapping collection window");
        }
        active_[window.port] = id;
    }
}

void Ledger::begin_period(std::size_t period, Time start, const Field& field) {
    if (in_period_ || period != history_.size() ||
        start != (history_.empty() ? 0 : history_.back().end)) {
        throw std::logic_error("cannot start a ledger period at this time");
    }
    open_ = {};
    open_.begin = start;
    open_.end = start;
    open_.ports.resize(plan_.ports.size());
    const auto amounts = inventory(plan_, field);
    for (const auto amount : amounts) {
        open_.stocks.push_back({amount, amount, 0, 0});
    }
    in_period_ = true;
}

void Ledger::post_step(const FluxIntegral& transfers, Time end) {
    if (!in_period_ || end <= open_.end || end > plan_.period_ends.at(history_.size()) ||
        transfers.port_mass.size() != plan_.ports.size() || transfers.port_volume.size() != plan_.ports.size() ||
        transfers.pipe_in.size() != plan_.pipes.size() || transfers.pipe_out.size() != plan_.pipes.size()) {
        throw std::logic_error("invalid ledger interval or transfer shape");
    }
    for (std::size_t i = 0; i < plan_.pipes.size(); ++i) {
        ensure(transfers.pipe_in[i]);
        ensure(transfers.pipe_out[i]);
    }
    for (std::size_t i = 0; i < plan_.ports.size(); ++i) {
        ensure(transfers.port_volume[i]);
        ensure(transfers.port_mass[i]);
        if (active_[i] != empty && end > plan_.windows[active_[i]].end) {
            throw std::logic_error("numerical step crosses collection close");
        }
    }
    for (std::size_t i = 0; i < plan_.pipes.size(); ++i) {
        open_.stocks[i].incoming += transfers.pipe_in[i];
        open_.stocks[i].outgoing += transfers.pipe_out[i];
    }
    for (std::size_t i = 0; i < plan_.ports.size(); ++i) {
        const auto volume = transfers.port_volume[i];
        const auto mass = transfers.port_mass[i];
        auto& ledger = open_.ports[i];
        ledger.total.add(volume, mass);
        if (plan_.ports[i].kind == PortKind::outlet) {
            if (active_[i] == empty) {
                ledger.unmanaged.add(volume, mass);
            } else {
                ledger.booked.add(volume, mass);
                receipts_[active_[i]].delivered.add(volume, mass);
            }
        }
    }
    open_.end = end;
    ++open_.steps;
}

void Ledger::complete_period(const Field& field) {
    if (!in_period_ || open_.end != plan_.period_ends.at(history_.size())) {
        throw std::logic_error("cannot close incomplete period");
    }
    const auto amounts = inventory(plan_, field);
    long double net_terminal = 0;
    long double terminal_scale = 0;
    long double net_stock = 0;
    long double stock_scale = 0;
    for (std::size_t i = 0; i < amounts.size(); ++i) {
        auto& stock = open_.stocks[i];
        stock.after = amounts[i];
        verify_stock(stock, plan_.pipes[i]);
        net_stock += static_cast<long double>(stock.after) - stock.before;
        stock_scale += static_cast<long double>(stock.after) + stock.before;
    }
    for (std::size_t i = 0; i < plan_.ports.size(); ++i) {
        const auto& terminal = open_.ports[i];
        const bool supply = plan_.ports[i].kind == PortKind::supply;
        verify_schedule(terminal, plan_.ports[i], plan_.periods[history_.size()].port_flows[i],
                        open_.end - open_.begin);
        net_terminal += supply ? terminal.total.mass : -terminal.total.mass;
        terminal_scale += terminal.total.mass;
    }
    if (!close(net_stock, net_terminal, terminal_scale + stock_scale)) {
        throw std::runtime_error("network tracer mass does not reconcile in " + plan_.periods[history_.size()].name);
    }
    open_.conservation_residual = static_cast<double>(net_stock - net_terminal);
    open_.nodes = inspect_junctions(plan_, history_.size(), open_);
    history_.push_back(std::move(open_));
    in_period_ = false;
}

void Ledger::finish() const {
    if (in_period_ || history_.size() != plan_.periods.size()) {
        throw std::logic_error("incomplete run ledger");
    }
    std::vector<Quantity> totals(plan_.ports.size());
    for (std::size_t i = 0; i < receipts_.size(); ++i) {
        if (!closed_[i]) {
            throw std::logic_error("collection window not settled");
        }
        const auto& amount = receipts_[i].delivered;
        const auto& window = plan_.windows[i];
        const auto scheduled = planned_volume(plan_, window);
        if (!close(amount.volume, scheduled, scheduled)) {
            throw std::runtime_error("receipt volume differs from collection schedule: " + window.name);
        }
        auto& port_total = totals[window.port];
        port_total.volume += amount.volume;
        port_total.mass += amount.mass;
    }
    for (std::size_t i = 0; i < plan_.ports.size(); ++i) {
        Quantity booked;
        for (const auto& period : history_) {
            booked.volume += period.ports[i].booked.volume;
            booked.mass += period.ports[i].booked.mass;
        }
        if (!close(booked.volume, totals[i].volume, booked.volume) ||
            !close(booked.mass, totals[i].mass, booked.mass)) {
            throw std::runtime_error("receipts do not reconcile with periods");
        }
    }
}

}
