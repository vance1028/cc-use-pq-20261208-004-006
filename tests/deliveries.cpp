#include "tests/support.hpp"
#include "delivery/output.hpp"

#include <limits>

namespace {
using namespace test;

void windows_cross_regimes_without_double_booking() {
    auto p = reversal();
    p.windows = {{"short",1,100000,300000,.1,8},
                 {"bridge",1,300000,600000,.2,8},
                 {"returning",3,460000,1000000,.6,8},
                 {"quiet",1,600000,1040000,0,0}};
    compile(p);
    const auto r = perform(p);
    check(r.periods.size() == 3 && r.receipts.size() == 4, "all named business periods reported");
    close(r.receipts[0].delivered.volume, .2, 1e-15, "first window samples inside one period");
    check(r.receipts[0].decision == Decision::accepted, "first shipment accepted");
    close(r.receipts[1].delivered.volume, .16, 1e-15, "second window only receives forward flow");
    check(r.receipts[1].decision == Decision::insufficient, "minimum overrides quality");
    close(r.receipts[2].delivered.volume, .66, 1e-15, "reverse window ignores closed flow");
    check(r.receipts[2].decision == Decision::accepted, "returned sample qualified");
    check(r.receipts[3].decision == Decision::no_volume, "closed outlet has no assay");
    close(r.periods[0].ports[1].unmanaged.volume, .1, 1e-15, "pre-window flow remains auditable");
    close(r.periods[0].ports[1].booked.volume, .36, 1e-15, "adjacent windows partition elapsed time");
    close(r.periods[1].ports[3].total.volume, .66, 1e-15, "reverse outlet receives only reverse flow");
    check(r.periods[0].steps == 3 && r.periods[1].steps == 2 && r.periods[2].steps == 3,
          "receipt and regime changes split steps at exact microseconds");
    for (const auto& period : r.periods) {
        close(period.conservation_residual, 0, 1e-12, "period stock change accounts external mass");
        for (const auto& stock : period.stocks) {
            close(stock.residual(), 0, 1e-12, "each segment inventory reconciles");
        }
    }
    const auto& forward = r.periods[0].stocks[0];
    const auto& reverse = r.periods[1].stocks[0];
    close(forward.after, reverse.before, 0, "turnaround preserves inherited mass");
    close(r.periods[2].stocks[0].after, reverse.after, 0, "no-flow regime leaves stock in place");
    const auto& source_reversed = r.periods[1].nodes[1];
    close(source_reversed.supplied.mass, source_reversed.pipe_departures.mass, 1e-13, "flushing source closes junction balance");
    close(r.periods[1].nodes[0].withdrawn.mass, reverse.outgoing, 1e-13, "nominal inlet receives reverse discharge");
    close(r.periods[2].nodes[0].pipe_arrivals.volume, 0, 0, "isolated junction has no arriving volume");
}

void receipts_weight_concentration_by_delivered_volume() {
    Plan p;
    p.requested_step = 170000;
    p.nodes = {{"closed_a"},{"closed_b"},{"tap"}};
    p.pipes = {{"isolated",0,1,1,10,10,4}};
    p.ports = {{"feed",2,PortKind::supply},{"meter",2,PortKind::outlet}};
    p.periods = {{"concentrated",500000,{0},{{2000,10},{2000,0}},0},
                 {"dilute",500000,{0},{{6000,2},{6000,0}},0}};
    p.windows = {{"combined",1,0,1000000,4,4}};
    compile(p);
    const auto r = perform(p);
    const auto& receipt = r.receipts[0];
    close(receipt.delivered.volume, 4, 1e-15, "independent weighted volume");
    close(receipt.delivered.mass, 16, 3e-15, "independent weighted tracer amount");
    close(receipt.delivered.assay(), 4, 1e-15, "time average would be 6 mg/L");
    check(receipt.decision == Decision::accepted, "exact concentration and volume limit is inclusive");
    p.windows[0].maximum_assay = 3.99;
    compile(p);
    check(perform(p).receipts[0].decision == Decision::exceeds, "positive-volume failing quality");
}

void simultaneous_receipts_do_not_mix_terminal_identifiers() {
    Plan p;
    p.requested_step = 250000;
    p.nodes = {{"a"},{"b"}};
    p.pipes = {{"line",0,1,1,1,1,5}};
    p.ports = {{"feed",0,PortKind::supply},{"out_a",1,PortKind::outlet},
               {"out_b",1,PortKind::outlet}};
    p.periods = {{"split",1000000,{2000},{{2000,5},{500,0},{1500,0}},0}};
    p.windows = {{"ticket_b",2,150000,950000,1,9},{"ticket_a",1,200000,520000,.1,9}};
    compile(p);
    const auto r = perform(p);
    close(r.receipts[0].delivered.volume, 1.2, 1e-15, "larger-rate terminal is independent");
    close(r.receipts[1].delivered.volume, .16, 1e-15, "small terminal window is independent");
    close(r.receipts[0].delivered.mass, 6, 1e-14, "meter b retains its proportional tracer");
    close(r.receipts[1].delivered.mass, .8, 1e-14, "meter a retains its proportional tracer");
    close(r.periods[0].ports[1].unmanaged.volume, .34, 1e-15, "terminal a unassigned segment");
    close(r.periods[0].ports[2].unmanaged.volume, .3, 1e-15, "terminal b unassigned segment");
}

void ledger_rejects_bad_clock_and_transfers_before_counting() {
    auto p = tube(1, 2, 0, 0, 800000, 400000, 100);
    p.windows = {{"ticket",1,0,400000,0,0}};
    compile(p);
    const auto field = initial_field(p);
    Ledger l(p);
    rejects([&] { l.events(p.events.back()); }, "does not match ledger time");
    l.events(p.events.front());
    rejects([&] { l.events(p.events.front()); }, "overlapping");
    l.begin_period(0,0,field);
    rejects([&] { l.begin_period(0,0,field); }, "cannot start");
    rejects([&] { l.complete_period(field); }, "incomplete period");
    FluxIntegral t{{.04,.04},{0,0},{0},{0}};
    auto invalid = t;
    invalid.port_mass[1] = std::numeric_limits<double>::quiet_NaN();
    rejects([&] { l.post_step(invalid,400000); }, "invalid conserved transfer");
    rejects([&] { l.post_step(t,400001); }, "crosses collection close");
    l.post_step(t,400000);
    l.events(p.events.back());
    l.post_step(t,800000);
    l.complete_period(field);
    l.finish();
    close(l.receipts()[0].delivered.volume, .04, 1e-15, "failed steps do not contribute volume");
    close(l.periods()[0].ports[1].unmanaged.volume, .04, 1e-15, "second step is unbooked");
    check(l.periods()[0].steps == 2, "exactly two accepted steps");
}

void mismatch_between_reports_and_field_is_detected() {
    auto p = tube(2, 2, 1, 3, 100000, 100000, 1000);
    compile(p);
    const auto initial = initial_field(p);
    auto field = initial;
    Transport solver(p);
    auto flux = solver.advance(p.periods[0],100000,field);
    Ledger broken(p);
    broken.begin_period(0,0,initial);
    flux.pipe_in[0] += 1;
    broken.post_step(flux,100000);
    rejects([&] { broken.complete_period(field); }, "tracer mass imbalance in pipe");
    Ledger terminal(p);
    terminal.begin_period(0,0,initial);
    flux.pipe_in[0] -= 1;
    flux.port_mass[0] += 1;
    terminal.post_step(flux,100000);
    rejects([&] { terminal.complete_period(field); }, "supplied tracer differs from plan");
    auto good_plan = reversal();
    compile(good_plan);
    const auto verified = perform(good_plan);
    auto shifted = verified.periods[1];
    shifted.ports[2].total.mass -= .1;
    shifted.ports[3].total.mass -= .1;
    rejects([&] { inspect_junctions(good_plan,1,shifted); }, "mass did not reconcile at junction");
    shifted = verified.periods.back();
    shifted.stocks[0].outgoing = .1;
    rejects([&] { inspect_junctions(good_plan,2,shifted); }, "isolated pipe");
}

void csv_distinguishes_no_volume_from_zero_assay() {
    auto p = reversal();
    p.pipes[0].initial = 0;
    p.periods[0].port_flows[0].concentration = 0;
    p.windows = {{"clean",1,0,400000,0,0},{"empty",1,460000,790000,0,0}};
    compile(p);
    const auto r = perform(p);
    std::ostringstream receipts, inventory, terminals, concentrations;
    write_receipts(receipts,p,r);
    write_inventory(inventory,p,r);
    write_terminals(terminals,p,r);
    write_concentration(concentrations,p,r);
    check(receipts.str().find("empty,destination,460000,790000,0,0,,0,0,no_volume") != std::string::npos,
          "empty field for no volume");
    check(receipts.str().find(",0,0,0,0,accepted\n") != std::string::npos,
          "zero tracer with positive volume serializes an assay");
    check(inventory.str().find(",tube,reverse,") != std::string::npos, "pipe direction in physical report");
    check(inventory.str().find(",tube,closed,") != std::string::npos, "pipe isolation in physical report");
    check(terminals.str().find("reverse,return,intake,delivered,") != std::string::npos,
          "meter reports nominal terminal identifiers");
    check(concentrations.str().find("1040000,tube,0,0.5,") != std::string::npos,
          "reversal does not change published physical origin");
    Quantity empty;
    rejects([&] { empty.assay(); }, "zero volume");
}

}

int main() {
    return test::suite([] {
        windows_cross_regimes_without_double_booking();
        receipts_weight_concentration_by_delivered_volume();
        simultaneous_receipts_do_not_mix_terminal_identifiers();
        ledger_rejects_bad_clock_and_transfers_before_counting();
        mismatch_between_reports_and_field_is_detected();
        csv_distinguishes_no_volume_from_zero_assay();
    });
}
