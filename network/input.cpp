#include "network/model.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <locale>
#include <map>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace handoff {
namespace {

class Line {
public:
    explicit Line(std::string text) : stream_(std::move(text)) {
        stream_.imbue(std::locale::classic());
    }

    std::string word(const char* label) {
        std::string value;
        if (!(stream_ >> value)) {
            throw std::runtime_error(std::string("missing ") + label);
        }
        return value;
    }

    template<typename T = Time>
    T integer(const char* label) {
        const auto value = word(label);
        T result{};
        const auto first = value.data();
        const auto last = first + value.size();
        const auto parsed = std::from_chars(first, last, result);
        if (parsed.ec != std::errc{} || parsed.ptr != last) {
            throw std::runtime_error(std::string("invalid integer for ") + label + ": " + value);
        }
        return result;
    }

    double number(const char* label) {
        const auto value = word(label);
        std::istringstream parser(value);
        parser.imbue(std::locale::classic());
        double result{};
        if (!(parser >> result) || !parser.eof() || !std::isfinite(result)) {
            throw std::runtime_error(std::string("invalid number for ") + label + ": " + value);
        }
        return result;
    }

    bool done() { return (stream_ >> std::ws).eof(); }

private:
    std::istringstream stream_;
};

class Names {
public:
    std::size_t lookup(const std::string& name) const {
        const auto it = keys_.find(name);
        if (it == keys_.end()) {
            throw std::runtime_error("unknown identifier: " + name);
        }
        return it->second;
    }

    void add(const std::string& name, std::size_t limit) {
        const auto index = keys_.size();
        if (index >= limit || !keys_.emplace(name, index).second) {
            throw std::runtime_error("too many declarations or duplicate identifier: " + name);
        }
    }

private:
    std::map<std::string, std::size_t> keys_;
};

class PlanReader {
public:
    void row(Line& line) {
        if (line.done()) {
            return;
        }
        const auto kind = line.word("record type");
        if (state_ == State::header) {
            read_header(kind, line);
        } else if (state_ == State::period) {
            read_period_row(kind, line);
        } else if (kind == "period") {
            open_period(line);
        } else if (kind == "window") {
            read_window(line);
        } else if (state_ == State::geometry) {
            read_geometry_row(kind, line);
        } else {
            throw std::runtime_error("geometry declarations must precede periods and windows");
        }
        if (!line.done()) {
            throw std::runtime_error("unexpected extra field");
        }
    }

    Plan finish() {
        if (state_ == State::header || state_ == State::period) {
            throw std::runtime_error("missing header or period end");
        }
        compile(plan_);
        return std::move(plan_);
    }

private:
    enum class State { header, geometry, period, calendar };

    void read_header(const std::string& kind, Line& line) {
        if (kind != "tracer-plan" || line.integer("version") != 1) {
            throw std::runtime_error("expected tracer-plan version 1");
        }
        state_ = State::geometry;
    }

    void read_geometry_row(const std::string& kind, Line& line) {
        if (kind == "step") {
            if (seen_step_) {
                throw std::runtime_error("duplicate step declaration");
            }
            plan_.requested_step = line.integer("step microseconds");
            seen_step_ = true;
        } else if (kind == "node") {
            auto name = line.word("node name");
            nodes_.add(name, 512);
            plan_.nodes.push_back({std::move(name)});
        } else if (kind == "pipe") {
            read_pipe(line);
        } else if (kind == "seed") {
            read_seed(line);
        } else if (kind == "supply" || kind == "outlet") {
            read_port(line, kind == "supply" ? PortKind::supply : PortKind::outlet);
        } else {
            throw std::runtime_error("unexpected declaration: " + kind);
        }
    }

    void read_pipe(Line& line) {
        Pipe p;
        p.name = line.word("pipe name");
        p.from = nodes_.lookup(line.word("from node"));
        p.to = nodes_.lookup(line.word("to node"));
        p.cells = line.integer<std::size_t>("cell count");
        p.length = line.number("length metres");
        p.litres = line.number("volume litres");
        p.initial = line.number("initial concentration");
        pipes_.add(p.name, 512);
        plan_.pipes.push_back(std::move(p));
    }

    void read_port(Line& line, PortKind kind) {
        auto name = line.word("port name");
        const auto node = nodes_.lookup(line.word("node name"));
        ports_.add(name, 512);
        plan_.ports.push_back({std::move(name), node, kind});
    }

    void read_seed(Line& line) {
        Seed range;
        range.pipe = pipes_.lookup(line.word("pipe name"));
        range.first = line.integer<std::size_t>("first seed cell");
        range.limit = line.integer<std::size_t>("end seed cell");
        range.assay = line.number("initial assay");
        if (plan_.seeds.size() >= 4096) {
            throw std::runtime_error("too many initial concentration ranges");
        }
        plan_.seeds.push_back(range);
    }

    void open_period(Line& line) {
        auto name = line.word("period name");
        const auto duration = line.integer("duration microseconds");
        periods_.add(name, 512);
        plan_.periods.push_back({std::move(name), duration,
             std::vector<Rate>(plan_.pipes.size()), std::vector<PortFlow>(plan_.ports.size()), 0});
        pipe_seen_.assign(plan_.pipes.size(), false);
        port_seen_.assign(plan_.ports.size(), false);
        state_ = State::period;
    }

    static void mark(std::vector<bool>& seen, std::size_t id) {
        if (seen[id]) {
            throw std::runtime_error("duplicate period flow assignment");
        }
        seen[id] = true;
    }

    void read_period_row(const std::string& kind, Line& line) {
        auto& period = plan_.periods.back();
        if (kind == "flow") {
            const auto id = pipes_.lookup(line.word("pipe name"));
            mark(pipe_seen_, id);
            period.pipe_flows[id] = line.integer("signed flow mL/s");
        } else if (kind == "terminal") {
            const auto id = ports_.lookup(line.word("port name"));
            mark(port_seen_, id);
            auto& flow = period.port_flows[id];
            flow.rate = line.integer("terminal flow mL/s");
            if (plan_.ports[id].kind == PortKind::supply) {
                flow.concentration = line.number("supply concentration");
            }
        } else if (kind == "end") {
            for (std::size_t i = 0; i < pipe_seen_.size(); ++i) {
                if (!pipe_seen_[i]) {
                    throw std::runtime_error("missing flow for " + plan_.pipes[i].name);
                }
            }
            for (std::size_t i = 0; i < port_seen_.size(); ++i) {
                if (!port_seen_[i]) {
                    throw std::runtime_error("missing terminal flow for " + plan_.ports[i].name);
                }
            }
            state_ = State::calendar;
        } else {
            throw std::runtime_error("unexpected record in period: " + kind);
        }
    }

    void read_window(Line& line) {
        Window window;
        window.name = line.word("window name");
        window.port = ports_.lookup(line.word("outlet name"));
        window.begin = line.integer("window start");
        window.end = line.integer("window end");
        window.minimum_volume = line.number("minimum litres");
        window.maximum_assay = line.number("maximum concentration");
        windows_.add(window.name, 4096);
        plan_.windows.push_back(std::move(window));
        state_ = State::calendar;
    }

    State state_{State::header};
    bool seen_step_{};
    Plan plan_;
    Names nodes_, pipes_, ports_, periods_, windows_;
    std::vector<bool> pipe_seen_, port_seen_;
};

}

Plan read_plan(std::istream& input) {
    constexpr std::size_t max_bytes = 16 * 1024 * 1024;
    constexpr std::size_t max_row = 1024;
    PlanReader reader;
    std::array<char, max_row + 2> bytes{};
    std::size_t cursor = 0;
    for (std::size_t line_number = 1; input.getline(bytes.data(), bytes.size()); ++line_number) {
        const auto count = static_cast<std::size_t>(input.gcount());
        const auto length = input.eof() ? count : count - 1;
        cursor += count;
        std::string row(bytes.data(), length);
        if (cursor > max_bytes || length > max_row || row.find('\0') != std::string::npos) {
            throw std::runtime_error("plan input exceeds record limits or contains NUL");
        }
        auto comment = row.find('#');
        if (comment != std::string::npos) {
            row.resize(comment);
        }
        try {
            Line line(std::move(row));
            reader.row(line);
        } catch (const std::runtime_error& error) {
            throw std::runtime_error("line " + std::to_string(line_number) + ": " + error.what());
        }
    }
    if (input.bad() || !input.eof()) {
        throw std::runtime_error("cannot read complete plan: record limits or I/O error");
    }
    return reader.finish();
}

Plan load_plan(const std::filesystem::path& input) {
    std::ifstream in(input, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open plan: " + input.string());
    }
    return read_plan(in);
}

}
