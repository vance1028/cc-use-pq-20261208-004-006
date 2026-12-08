#include "numerics/transport.hpp"

#include <algorithm>
#include <stdexcept>

namespace handoff {

Field initial_field(const Plan& plan) {
    Field field;
    field.reserve(plan.cell_count());
    for (const auto& pipe : plan.pipes) {
        field.insert(field.end(), pipe.cells, pipe.initial);
    }
    for (const auto& seed : plan.seeds) {
        const auto offset = plan.offsets[seed.pipe];
        std::fill(field.begin() + offset + seed.first, field.begin() + offset + seed.limit, seed.assay);
    }
    return field;
}

double pipe_inventory(const Plan& plan, const Field& field, std::size_t pipe) {
    long double sum = 0;
    for (std::size_t i = plan.offsets.at(pipe); i < plan.offsets.at(pipe + 1); ++i) {
        sum += field[i];
    }
    return static_cast<double>(sum * plan.pipes[pipe].cell_volume());
}

std::vector<double> inventory(const Plan& plan, const Field& field) {
    if (field.size() != plan.cell_count()) {
        throw std::logic_error("field length does not match network");
    }
    std::vector<double> amounts;
    amounts.reserve(plan.pipes.size());
    for (std::size_t pipe = 0; pipe < plan.pipes.size(); ++pipe) {
        amounts.push_back(pipe_inventory(plan, field, pipe));
    }
    return amounts;
}

}
