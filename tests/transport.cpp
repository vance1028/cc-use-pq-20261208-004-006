#include "tests/support.hpp"

#include <numeric>

namespace {
using namespace test;

Plan junction() {
    Plan p;
    p.requested_step = 300000;
    p.nodes = {{"first"}, {"mixer"}, {"out"}};
    p.pipes = {{"first_leg",0,1,1,2,2,8}, {"second_leg",1,2,1,1,1,1}};
    p.ports = {{"first_supply",0,PortKind::supply},{"side_supply",1,PortKind::supply},
               {"side_delivery",1,PortKind::outlet},{"end_delivery",2,PortKind::outlet}};
    p.periods = {{"delivery",300000,{1000,1500},{{1000,10},{1000,2},{500,0},{1500,0}},0}};
    compile(p);
    return p;
}

void exact_node_mixing_and_booked_fluxes() {
    const auto p = junction();
    const auto before = initial_field(p);
    Routing first;
    route(p, p.periods[0], before, first);
    close(first.junction_assays[0], 10, 0, "source assay");
    close(first.junction_assays[1], 5, 0, "equal volume mix before first substage");
    close(first.outlet_mass_rates[2], 2.5, 0, "outlet receives same mixture as outgoing pipe");
    close(first.pipes[1].entering, 7.5, 0, "second pipe receives mixed assay");
    close(first.pipes[1].leaving, 1.5, 0, "one cell downstream");
    auto field = before;
    Transport t(p);
    const auto result = t.advance(p.periods[0], 300000, field);
    // Independent two-reservoir balance after Euler substep: C1=8.3,
    // C2=2.8. Recompute node mixture, then take the trapezoidal integral.
    close(field[0], 8.2775, 1e-13, "two stage first cell");
    close(field[1], 2.42875, 1e-13, "two stage second cell");
    close(result.port_volume[2], .15, 1e-14, "side terminal volume");
    close(result.port_mass[2], .76125, 1e-14, "side terminal integrated tracer");
    close(result.port_mass[3], .855, 1e-14, "downstream terminal integrated tracer");
    close(result.pipe_in[1], 2.28375, 1e-14, "same exterior mixer flux");
    close(result.pipe_out[1], .855, 1e-14, "shared pipe/outlet flux");
    close(result.port_mass[0] + result.port_mass[1] - result.port_mass[2] - result.port_mass[3],
         2 * (field[0] - before[0]) + field[1] - before[1], 1e-13, "global mass reference");
}

void independent_exponential_convergence() {
    const auto error = [](Time step) {
        auto p = tube(1, 5, 1, 7, 2000000, step, 2000);
        compile(p);
        const auto result = perform(p);
        const auto reference = 7 - 6 * std::exp(-0.8);
        const auto intake = 7 * 2 * 2;
        const auto delivery = intake - 5 * (reference - 1);
        close(result.periods[0].ports[1].total.mass, delivery, 5 * std::abs(result.field[0] - reference) + 1e-11,
            "exported mass follows same-order exact balance");
        return std::abs(result.field[0] - reference);
    };
    const auto coarse = error(400000);
    const auto medium = error(200000);
    const auto fine = error(100000);
    std::cout << "exponential errors mg/L " << coarse << ' ' << medium << ' ' << fine << '\n';
    check(coarse / medium > 4 && coarse / medium < 5, "temporal accuracy first halving");
    check(medium / fine > 4 && medium / fine < 5, "temporal accuracy second halving");
    check(fine < .0013, "absolute tracer accuracy");
}

double bump(double x) {
    constexpr double lower = .23;
    constexpr double upper = .57;
    if (x < lower || x > upper) {
        return 2;
    }
    const auto scale = std::acos(-1.0) / (upper - lower);
    return 2 + 5 * std::pow(std::sin(scale * (x - lower)), 4);
}

double cell_mean(double x, double dx) {
    double total = 0;
    for (unsigned i = 0; i < 24; ++i) {
        total += bump(x + dx * (i + .5) / 24);
    }
    return total / 24;
}

double transported_profile(std::size_t n) {
    auto p = tube(n, 1, 2, 2, 90000, 250, 1000);
    compile(p);
    const double dx = 1.0 / n;
    Field init(n);
    for (std::size_t i = 0; i < n; ++i) {
        init[i] = cell_mean(i * dx, dx);
    }
    const auto run = perform(p, init);
    double difference = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const auto exact = cell_mean(i * dx - .09, dx);
        difference += std::abs(run.field[i] - exact) * dx;
        check(run.field[i] >= 1.999999 && run.field[i] <= 7.000001, "limited solution stays bounded");
    }
    close(run.periods[0].conservation_residual, 0, 1e-10, "spatial reference mass balances");
    return difference;
}

void smooth_pulse_refines_in_space() {
    const auto coarse = transported_profile(32);
    const auto medium = transported_profile(64);
    const auto fine = transported_profile(128);
    const auto finest = transported_profile(256);
    std::cout << "spatial L1 errors mg/L " << coarse << ' ' << medium << ' ' << fine
              << ' ' << finest << '\n';
    check(coarse / medium > 2.3 && medium / fine > 2.5, "smooth profile converges faster than first order");
    check(fine / finest > 2.5 && finest < .005, "fine-grid cell average error");
}

void direction_reverses_faces_not_array() {
    auto p = reversal();
    compile(p);
    Field f{1,2,8};
    Transport t(p);
    const auto positive = t.advance(p.periods[0],100000,f);
    check(f[0] > 1 && f[2] < 8, "forward injection arrives at nominal cell zero");
    check(positive.port_mass[1] > 0.7, "largest original concentration leaves forward port");
    Field r{1,2,8};
    const auto reverse = t.advance(p.periods[1],100000,r);
    check(r[2] < 8 && r[0] > 1, "reverse flow injects at last cell and moves toward first");
    close(reverse.port_mass[1], 0, 0, "forward outlet no longer has flow");
    check(reverse.port_mass[3] > 0.2 && reverse.port_mass[3] < 0.3, "reverse outlet sees old inlet cell");
    const auto still = r;
    t.advance(p.periods[2],100000,r);
    check(r == still, "closed pipe preserves spatial order and inventory");
}

void empty_and_constant_fields_never_create_tracer() {
    for (double concentration : {0.0, 7.25}) {
        auto p = reversal();
        p.pipes[0].initial = concentration;
        p.periods[0].port_flows[0].concentration = concentration;
        p.periods[1].port_flows[2].concentration = concentration;
        compile(p);
        const auto result = perform(p);
        for (auto value : result.field) {
            close(value, concentration, 2e-15, "uniform solution through every event");
        }
    }
    auto p = junction();
    Transport t(p);
    auto field = initial_field(p);
    rejects([&] { t.advance(p.periods[0],0,field); }, "violates the compiled");
    rejects([&] { t.advance(p.periods[0],300001,field); }, "violates the compiled");
    rejects([&] { perform(p,{99}); }, "invalid initial");
    rejects([&] { perform(p,{0,-1}); }, "invalid initial");
}

void counterflow_through_two_pipes_recirculates_without_loss() {
    Plan p;
    p.requested_step = 170000;
    p.nodes = {{"a"},{"b"}};
    p.pipes = {{"east",0,1,3,5,3,0},{"west",0,1,5,5,8,0}};
    p.periods = {{"ring",1900000,{900,-900},{},0}};
    compile(p);
    Field init{8,2,1,7,4,0,3,2};
    const auto before = inventory(p, init);
    const auto result = perform(p, init);
    const auto after = inventory(p, result.field);
    close(std::accumulate(after.begin(),after.end(),0.0),
          std::accumulate(before.begin(),before.end(),0.0), 1e-12, "closed loop preserves whole inventory");
    check(std::abs(before[0] - after[0]) > .1, "each segment can change inventory");
    close(result.periods[0].stocks[0].outgoing, result.periods[0].stocks[1].incoming,
          1e-12, "east discharge enters west");
    close(result.periods[0].stocks[1].outgoing, result.periods[0].stocks[0].incoming,
          1e-12, "west discharge completes ring");
}

}

int main() {
    return test::suite([] {
        exact_node_mixing_and_booked_fluxes();
        independent_exponential_convergence();
        smooth_pulse_refines_in_space();
        direction_reverses_faces_not_array();
        empty_and_constant_fields_never_create_tracer();
        counterflow_through_two_pipes_recirculates_without_loss();
    });
}
