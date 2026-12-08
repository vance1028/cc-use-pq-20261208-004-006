#include "delivery/output.hpp"

#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <stdexcept>

namespace handoff {
namespace fs = std::filesystem;
namespace {

void format_numeric(std::ostream& out) {
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<long double>::max_digits10);
}

const char* direction(Rate flow) {
    if (flow > 0) {
        return "forward";
    }
    return flow == 0 ? "closed" : "reverse";
}

void verify_new_destination(const fs::path& path) {
    if (fs::symlink_status(path).type() != fs::file_type::not_found) {
        throw std::runtime_error("output already exists: " + path.string());
    }
}

class Staging {
public:
    explicit Staging(fs::path final_path) : destination_(std::move(final_path)), path_(destination_) {
        if (destination_.filename().empty() || destination_.filename() == "." ||
            destination_.filename() == "..") {
            throw std::runtime_error("output must name a new directory");
        }
        verify_new_destination(destination_);
        path_ += ".incomplete";
        if (!fs::create_directory(path_)) {
            throw std::runtime_error("another publication is pending: " + path_.string());
        }
    }

    Staging(const Staging&) = delete;
    Staging& operator=(const Staging&) = delete;
    ~Staging() {
        if (!published_) {
            std::error_code ignored;
            fs::remove_all(path_, ignored);
        }
    }

    const fs::path& path() const { return path_; }

    void commit() {
        verify_new_destination(destination_);
        fs::rename(path_, destination_);
        published_ = true;
    }
private:
    fs::path destination_, path_;
    bool published_{};
};

struct Member {
    const char* name;
    void (*write)(std::ostream&, const Plan&, const RunSummary&);
};

}

void write_receipts(std::ostream& out, const Plan& plan, const RunSummary& run) {
    format_numeric(out);
    out << "receipt,outlet,start_us,end_us,volume_L,tracer_mg,assay_mg_per_L,"
           "minimum_L,maximum_mg_per_L,decision\n";
    for (std::size_t i = 0; i < plan.windows.size(); ++i) {
        const auto& window = plan.windows[i];
        const auto& receipt = run.receipts[i];
        const auto& delivered = receipt.delivered;
        out << window.name << ',' << plan.ports[window.port].name << ',' << window.begin << ','
            << window.end << ',' << delivered.volume << ',' << delivered.mass << ',';
        if (delivered.volume != 0) {
            out << delivered.assay();
        }
        out << ',' << window.minimum_volume << ',' << window.maximum_assay << ','
            << decision_name(receipt.decision) << '\n';
    }
}

void write_inventory(std::ostream& out, const Plan& plan, const RunSummary& run) {
    format_numeric(out);
    out << "period,start_us,end_us,steps,pipe,direction,before_mg,after_mg,in_mg,out_mg,"
           "pipe_residual_mg,network_residual_mg\n";
    for (std::size_t period = 0; period < plan.periods.size(); ++period) {
        const auto& p = plan.periods[period];
        const auto& frame = run.periods[period];
        for (std::size_t i = 0; i < plan.pipes.size(); ++i) {
            const auto& stock = frame.stocks[i];
            out << p.name << ',' << frame.begin << ',' << frame.end << ',' << frame.steps << ','
                << plan.pipes[i].name << ',' << direction(p.pipe_flows[i]) << ','
                << stock.before << ',' << stock.after << ',' << stock.incoming << ',' << stock.outgoing
                << ',' << stock.residual() << ',' << frame.conservation_residual << '\n';
        }
    }
}

void write_terminals(std::ostream& out, const Plan& plan, const RunSummary& run) {
    format_numeric(out);
    out << "period,port,node,role,volume_L,tracer_mg,in_window_L,in_window_mg,"
           "outside_window_L,outside_window_mg\n";
    for (std::size_t period = 0; period < plan.periods.size(); ++period) {
        const auto& frame = run.periods[period];
        for (std::size_t i = 0; i < plan.ports.size(); ++i) {
            const auto& port = plan.ports[i];
            const auto& totals = frame.ports[i];
            const char* role = port.kind == PortKind::supply ? "supplied" : "delivered";
            out << plan.periods[period].name << ',' << port.name << ',' << plan.nodes[port.node].name
                << ',' << role << ',' << totals.total.volume << ',' << totals.total.mass
                << ',' << totals.booked.volume << ',' << totals.booked.mass << ','
                << totals.unmanaged.volume << ',' << totals.unmanaged.mass << '\n';
        }
    }
}

void write_concentration(std::ostream& out, const Plan& plan, const RunSummary& run) {
    format_numeric(out);
    out << "time_us,pipe,cell,from_metres,concentration_mg_per_L\n";
    for (std::size_t i = 0; i < plan.pipes.size(); ++i) {
        const auto& pipe = plan.pipes[i];
        for (std::size_t cell = 0; cell < pipe.cells; ++cell) {
            const auto id = plan.offsets[i] + cell;
            out << plan.duration() << ',' << pipe.name << ',' << cell << ','
                << pipe.length * (cell + 0.5) / pipe.cells << ',' << run.field[id] << '\n';
        }
    }
}

void write_junctions(std::ostream& out, const Plan& plan, const RunSummary& run) {
    format_numeric(out);
    out << "period,junction,external_in_L,pipe_in_L,pipe_out_L,external_out_L,"
           "external_in_mg,pipe_in_mg,pipe_out_mg,external_out_mg,volume_residual_L,mass_residual_mg\n";
    for (std::size_t period = 0; period < run.periods.size(); ++period) {
        for (std::size_t node = 0; node < plan.nodes.size(); ++node) {
            const auto& balance = run.periods[period].nodes[node];
            out << plan.periods[period].name << ',' << plan.nodes[node].name
                << ',' << balance.supplied.volume << ',' << balance.pipe_arrivals.volume
                << ',' << balance.pipe_departures.volume << ',' << balance.withdrawn.volume
                << ',' << balance.supplied.mass << ',' << balance.pipe_arrivals.mass
                << ',' << balance.pipe_departures.mass << ',' << balance.withdrawn.mass
                << ',' << balance.volume_residual() << ',' << balance.mass_residual() << '\n';
        }
    }
}

void export_bundle(const fs::path& path, const Plan& plan, const RunSummary& run) {
    Staging stage(path);
    const Member files[] = {{"receipts.csv", write_receipts}, {"inventory.csv", write_inventory},
                            {"terminals.csv", write_terminals}, {"junctions.csv", write_junctions},
                            {"field.csv", write_concentration}};
    for (const auto& file : files) {
        std::ofstream out(stage.path() / file.name, std::ios::binary);
        out.exceptions(std::ios::failbit | std::ios::badbit);
        file.write(out, plan, run);
        out.close();
    }
    stage.commit();
}

}
