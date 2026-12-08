#pragma once
#include "numerics/transport.hpp"

namespace handoff {

struct Quantity {
    long double volume{};
    long double mass{};
    Quantity& add(double litres, double milligrams);
    double assay() const;
};

enum class Decision { no_volume, insufficient, exceeds, accepted };
const char* decision_name(Decision value);

struct Receipt {
    Quantity delivered;
    Decision decision{};
};

struct SegmentStock {
    double before{}, after{};
    long double incoming{}, outgoing{};
    double residual() const;
};

struct PortBalance {
    Quantity total;
    Quantity booked;
    Quantity unmanaged;
};

struct JunctionBalance {
    Quantity supplied;
    Quantity pipe_arrivals;
    Quantity pipe_departures;
    Quantity withdrawn;
    long double volume_residual() const noexcept;
    long double mass_residual() const noexcept;
};

struct PeriodLedger {
    Time begin{}, end{};
    std::size_t steps{};
    double conservation_residual{};
    std::vector<SegmentStock> stocks;
    std::vector<PortBalance> ports;
    std::vector<JunctionBalance> nodes;
};

std::vector<JunctionBalance> inspect_junctions(const Plan& plan, std::size_t period,
                                               const PeriodLedger& frame);

class Ledger {
public:
    explicit Ledger(const Plan& plan);
    void events(const Event& event);
    void begin_period(std::size_t period, Time start, const Field& field);
    void post_step(const FluxIntegral& transfers, Time end);
    void complete_period(const Field& field);
    void finish() const;
    const std::vector<Receipt>& receipts() const noexcept { return receipts_; }
    const std::vector<PeriodLedger>& periods() const noexcept { return history_; }
private:
    const Plan& plan_;
    std::vector<Receipt> receipts_;
    std::vector<std::size_t> active_;
    std::vector<bool> closed_;
    std::vector<PeriodLedger> history_;
    PeriodLedger open_;
    bool in_period_{};
};

}
