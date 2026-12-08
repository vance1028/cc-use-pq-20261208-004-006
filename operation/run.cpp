#include "operation/run.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace handoff {
namespace {

class Timeline {
public:
    explicit Timeline(const Plan& plan) : plan_(plan) {}
    Time current() const noexcept { return clock_; }

    void notify(Ledger& ledger) {
        if (next_ < plan_.events.size() && plan_.events[next_].at == clock_) {
            ledger.events(plan_.events[next_++]);
        }
    }

    Time step_to(Time period_end, Time limit) const {
        const auto end = next_ < plan_.events.size()
            ? std::min(period_end, plan_.events[next_].at)
            : period_end;
        const auto elapsed = std::min(limit, end - clock_);
        if (elapsed <= 0) {
            throw std::logic_error("no positive step before next timeline event");
        }
        return elapsed;
    }

    void after_step(Time elapsed) { clock_ += elapsed; }
private:
    const Plan& plan_;
    std::size_t next_{};
    Time clock_{};
};

}

RunSummary perform(const Plan& plan) {
    return perform(plan, initial_field(plan));
}

RunSummary perform(const Plan& plan, Field field) {
    if (field.size() != plan.cell_count() ||
        std::any_of(field.begin(), field.end(), [](double value) {
            return !(value >= 0 && value <= max_concentration);
        })) {
        throw std::runtime_error("invalid initial concentration field");
    }
    Timeline timeline(plan);
    Transport simulator(plan);
    Ledger ledger(plan);
    std::size_t total_steps = 0;
    timeline.notify(ledger);
    for (std::size_t p = 0; p < plan.periods.size(); ++p) {
        const auto end = plan.period_ends[p];
        const auto& period = plan.periods[p];
        ledger.begin_period(p, timeline.current(), field);
        while (timeline.current() < end) {
            const auto step = timeline.step_to(end, period.max_step);
            try {
                const auto& transfers = simulator.advance(period, step, field);
                ledger.post_step(transfers, timeline.current() + step);
            } catch (const std::runtime_error& error) {
                throw std::runtime_error(period.name + " at " + std::to_string(timeline.current()) +
                                         " us: " + error.what());
            }
            timeline.after_step(step);
            ++total_steps;
            timeline.notify(ledger);
        }
        ledger.complete_period(field);
    }
    ledger.finish();
    return {std::move(field), ledger.receipts(), ledger.periods(), total_steps};
}

}
