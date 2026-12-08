#pragma once
#include "network/model.hpp"

namespace handoff {

using Field = std::vector<double>;

struct PipeFlux {
    double rate{};
    double entering{};
    double leaving{};
};

struct Routing {
    std::vector<double> junction_assays;
    std::vector<PipeFlux> pipes;
    std::vector<double> outlet_mass_rates;
};

struct FluxIntegral {
    std::vector<double> port_volume;
    std::vector<double> port_mass;
    std::vector<double> pipe_in;
    std::vector<double> pipe_out;
};

Field initial_field(const Plan& plan);
double pipe_inventory(const Plan& plan, const Field& field, std::size_t pipe);
std::vector<double> inventory(const Plan& plan, const Field& field);
void route(const Plan& plan, const Period& period, const Field& field, Routing& routing);

class Transport {
public:
    explicit Transport(const Plan& plan);
    const FluxIntegral& advance(const Period& period, Time elapsed, Field& field);
private:
    void euler(const Period& period, Time elapsed, const Field& before, Field& after, Routing& routing);
    const Plan& plan_;
    Field stage_one_, stage_two_;
    Routing first_, second_;
    FluxIntegral integral_;
};

}
