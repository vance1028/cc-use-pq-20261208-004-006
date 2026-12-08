#include "tests/support.hpp"

#include <array>

namespace {
using namespace test;

const std::string valid = R"(# Delivery protocol
tracer-plan 1
node factory
node terminal
step 300001
pipe link factory terminal 4 16 4 2.5
supply source factory
outlet return factory
supply flush terminal
outlet drain terminal
period load 895000
flow link 1000
terminal source 1000 3.1
terminal return 0
terminal flush 0 1
terminal drain 1000
end
period reversed 720000
flow link -1200
terminal source 0 5
terminal return 1200
terminal flush 1200 1
terminal drain 0
end
window tail drain 700000 1100000 .10 5
window flush_check return 895000 1615000 .15 5 # exact endpoint
)";

void full_contract_resolves_names_and_order() {
    const auto p = decode(valid);
    check(p.nodes.size() == 2 && p.pipes.size() == 1, "named topology");
    check(p.pipes[0].from == 0 && p.pipes[0].to == 1, "nominal node indices");
    close(p.pipes[0].length, 16, 0, "length");
    close(p.pipes[0].cell_volume(), 1, 0, "volume divided over cells");
    close(p.pipes[0].initial, 2.5, 0, "preserved initial assay");
    check(p.ports[1].kind == PortKind::outlet && p.ports[1].node == 0, "direction per terminal");
    check(p.offsets == std::vector<std::size_t>({0,4}), "cell index range");
    check(p.period_ends == std::vector<Time>({895000,1615000}), "calendar endpoints");
    check(p.periods[0].pipe_flows[0] == 1000 && p.periods[1].pipe_flows[0] == -1200, "signed rates");
    close(p.periods[0].port_flows[0].concentration, 3.1, 1e-15, "rate assay mapping");
    check(p.events.size() == 4, "independent outlet windows");
    check(p.events[0].at == 700000 && p.events[0].opening == std::vector<std::size_t>{0}, "first open");
    check(p.events[1].at == 895000 && p.events[1].opening == std::vector<std::size_t>{1}, "phase opening");
    check(p.events[2].closing == std::vector<std::size_t>{0} &&
          p.events.back().closing == std::vector<std::size_t>{1}, "close offsets");
    check(p.periods[0].max_step == 300001 && p.periods[1].max_step == 300001, "safe requested step retained");
}

void validation_guards_geometry_and_flow() {
    struct Invalid { const char* token; const char* replacement; const char* diagnostic; };
    const std::array conditions{
        Invalid{"tracer-plan 1","tracer-plan 2","expected tracer-plan version 1"},
        Invalid{"node terminal","node factory","duplicate identifier"},
        Invalid{"link factory terminal","link factory elsewhere","unknown identifier"},
        Invalid{"link factory terminal","link factory factory","endpoints"},
        Invalid{"terminal 4 16","terminal 0 16","cell count"},
        Invalid{"terminal 4 16","terminal 262145 16","cell count"},
        Invalid{"terminal 4 16","terminal -1 16","invalid integer"},
        Invalid{"4 16 4 2.5","4 0 4 2.5","pipe properties"},
        Invalid{"4 16 4 2.5","4 16 4 -2.5","pipe properties"},
        Invalid{"terminal flush 0 1","terminal flush 0 1\nignored","unexpected"},
        Invalid{"terminal flush 0 1","terminal flush 0 nan","invalid number"},
        Invalid{"terminal flush 0 1","terminal flush 0 1.2q","invalid number"},
        Invalid{"terminal flush 0 1","terminal flush 0 1 extra","extra field"},
        Invalid{"terminal flush 0 1","terminal flush 0 -1","terminal rate or assay"},
        Invalid{"terminal drain 1000","terminal drain 999","volume imbalance"},
        Invalid{"terminal drain 1000","terminal drain -1","terminal rate or assay"},
        Invalid{"terminal return 0","terminal return 0 1","extra field"},
        Invalid{"flow link 1000","flow missing 1000","unknown identifier"},
        Invalid{"flow link 1000","flow link -9223372036854775808","pipe flow outside"},
        Invalid{"flow link 1000\n","","missing flow"},
        Invalid{"terminal drain 1000\n","","missing terminal flow"},
        Invalid{"flow link 1000","flow link 1000\nflow link 1000","duplicate period"},
        Invalid{"end\nperiod reversed","period reversed","unexpected record in period"},
        Invalid{"period reversed 720000","period reversed 0","duration"},
        Invalid{"period reversed 720000","period reversed 604800000000","duration"},
        Invalid{"step 300001","step 0","invalid plan limits"},
        Invalid{"step 300001","step 300001\nstep 300001","duplicate step"},
        Invalid{"window tail drain","window tail source","invalid collection window"},
        Invalid{"700000 1100000 .10 5","700000 700000 .10 5","invalid collection window"},
        Invalid{"700000 1100000 .10 5","-1 1100000 .10 5","invalid collection window"},
        Invalid{"895000 1615000","895000 1615001","invalid collection window"},
        Invalid{"895000 1615000 .15 5","895000 1615000 -1 5","invalid collection window"},
        Invalid{"window flush_check return","window tail return","duplicate identifier"},
        Invalid{"window flush_check return","window flush_check drain","overlapping collection windows"}
    };
    for (const auto& condition : conditions) {
        rejects([&] { decode(replace(valid, condition.token, condition.replacement)); }, condition.diagnostic);
    }
}

void parser_accepts_comments_and_detects_misplaced_rows() {
    auto alternate = std::string{};
    for (auto c : valid) {
        if (c == '\n') {
            alternate += '\r';
        }
        alternate += c;
    }
    check(decode(alternate).duration() == decode(valid).duration(), "Windows line endings");
    check(decode(valid.substr(0, valid.size() - 1)).windows.size() == 2, "EOF without final newline");
    rejects([&] { decode(std::string(1025, 'x')); }, "record limits");
    rejects([&] { decode(valid + std::string(1, '\0')); }, "contains NUL");
    rejects([&] { decode("# empty\n"); }, "missing header");
    rejects([&] { decode(valid + "node new\n"); }, "geometry declarations");
    rejects([&] { decode(valid + "period dangling 5\n"); }, "period end");
    rejects([&] { decode(replace(valid, "window tail drain", "window invalid,name drain")); }, "invalid or duplicate identifier");
    rejects([&] { decode(replace(valid, "step 300001", "step")); }, "missing step microseconds");
}

void compiled_work_and_step_are_bounded() {
    auto p = tube(4, 4, 0, 0, 1000000, 1000000, 3000);
    compile(p);
    check(p.periods[0].max_step == 150000, "CFL applies in flow direction");
    auto reversed = reversal();
    reversed.requested_step = 1000000;
    compile(reversed);
    check(reversed.periods[0].max_step == 450000, "forward step limit");
    check(reversed.periods[1].max_step == 225000, "reverse absolute flow limit");
    check(reversed.periods[2].max_step == 1000000, "zero flow imposes no CFL limit");
    auto stiff = tube(2, .001, 0, 0, 1000000, 1000000, 100000000);
    rejects([&] { compile(stiff); }, "below one microsecond");
    auto excess = tube(1024, 1024, 0, 0, 1000000, 1, 100);
    rejects([&] { compile(excess); }, "cell-step budget");
    auto exact = decode(valid + "window start_next drain 1100000 1120000 0 0\n");
    auto event = std::find_if(exact.events.begin(), exact.events.end(),
        [](const Event& e) { return e.at == 1100000; });
    check(event != exact.events.end() && event->closing.size() == 1 && event->opening.size() == 1,
          "adjacent windows share a single timeline event");
}

void seed_ranges_are_local_and_non_overlapping() {
    const auto text = replace(valid, "supply source factory",
        "seed link 1 3 7\nsupply source factory");
    const auto plan = decode(text);
    check(initial_field(plan) == Field({2.5,7,7,2.5}), "range replaces the specified nominal cells");
    rejects([&] { decode(replace(text, "seed link 1 3 7", "seed link 1 5 7")); }, "invalid initial");
    rejects([&] { decode(replace(text, "seed link 1 3 7", "seed link 1 3 7\nseed link 2 4 1")); }, "overlapping initial");
    const auto adjacent = decode(replace(text, "seed link 1 3 7", "seed link 1 3 7\nseed link 3 4 0"));
    check(initial_field(adjacent) == Field({2.5,7,7,0}), "adjacent ranges are independent");
}

}

int main() {
    return test::suite([] {
        full_contract_resolves_names_and_order();
        validation_guards_geometry_and_flow();
        parser_accepts_comments_and_detects_misplaced_rows();
        compiled_work_and_step_are_bounded();
        seed_ranges_are_local_and_non_overlapping();
    });
}
