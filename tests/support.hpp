#pragma once
#include "operation/run.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace test {

using namespace handoff;

inline void check(bool predicate, const std::string& label) {
    if (!predicate) {
        throw std::runtime_error(label);
    }
}

inline void close(double result, double reference, double tolerance, const std::string& label) {
    if (!std::isfinite(result) || std::abs(result - reference) > tolerance) {
        std::ostringstream message;
        message << label << ": expected " << reference << ", got " << result
                << ", tolerance " << tolerance;
        throw std::runtime_error(message.str());
    }
}

template<typename Job>
void rejects(Job task, const std::string& wording) {
    try {
        task();
    } catch (const std::exception& problem) {
        check(std::string(problem.what()).find(wording) != std::string::npos,
            "unexpected diagnostic: " + std::string(problem.what()));
        return;
    }
    throw std::runtime_error("expected rejection: " + wording);
}

template<typename Job>
int suite(Job run) {
    try {
        run();
        return 0;
    } catch (const std::exception& problem) {
        std::cerr << problem.what() << '\n';
        return 1;
    }
}

inline Plan decode(const std::string& source) {
    std::istringstream in(source);
    return read_plan(in);
}

inline std::string replace(std::string source, const std::string& from, const std::string& to) {
    const auto start = source.find(from);
    check(start != std::string::npos, "missing test source text: " + from);
    source.replace(start, from.size(), to);
    return source;
}

inline Plan tube(std::size_t cells, double volume, double initial, double feed,
                 Time duration, Time step, Rate rate) {
    Plan p;
    p.requested_step = step;
    p.nodes = {{"intake"}, {"receiver"}};
    p.pipes = {{"tube", 0, 1, cells, volume, volume, initial}};
    p.ports = {{"source",0,PortKind::supply},{"destination",1,PortKind::outlet}};
    p.periods = {{"forward",duration,{rate},{{rate,feed},{rate,0}},0}};
    return p;
}

inline Plan reversal() {
    auto p = tube(3, 3, 3, 9, 460000, 200000, 1000);
    p.ports.push_back({"flush",1,PortKind::supply});
    p.ports.push_back({"return",0,PortKind::outlet});
    p.periods[0].port_flows.resize(4);
    p.periods.push_back({"reverse",330000,{-2000},{{0,0},{0,0},{2000,1},{2000,0}},0});
    p.periods.push_back({"rest",250000,{0},std::vector<PortFlow>(4),0});
    return p;
}

}
