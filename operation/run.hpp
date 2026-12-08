#pragma once
#include "delivery/ledger.hpp"

namespace handoff {

struct RunSummary {
    Field field;
    std::vector<Receipt> receipts;
    std::vector<PeriodLedger> periods;
    std::size_t steps{};
};

RunSummary perform(const Plan& plan);
RunSummary perform(const Plan& plan, Field field);

}
