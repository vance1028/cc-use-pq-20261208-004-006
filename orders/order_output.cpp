#include "orders/order_output.hpp"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <stdexcept>

namespace handoff::orders {
namespace fs = std::filesystem;
namespace {

void format_numeric(std::ostream& out) {
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<long double>::max_digits10);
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
    void (*write)(std::ostream&, const OrderPlan&, const OrderRun&);
};

}  // namespace

void write_orders_csv(std::ostream& out, const OrderPlan&, const OrderRun& run) {
    format_numeric(out);
    out << "order,priority,begin_us,end_us,quality_cap_mg_per_L,max_volume_L,"
           "received_volume_L,received_mass_mg,assay_mg_per_L,quota_remaining_L,"
           "allocations,status,note\n";
    for (const auto& order : run.orders) {
        const auto& spec = order.spec;
        out << spec.name << ',' << spec.priority << ',' << spec.begin << ',' << spec.end << ','
            << spec.max_assay << ',' << spec.quota_litres << ',' << order.received.volume << ','
            << order.received.mass << ',';
        if (order.received.volume != 0) {
            out << order.received.assay();
        }
        const long double quota_remaining =
            std::max(0.0L, spec.quota_litres - order.received.volume);
        out << ',' << quota_remaining << ',' << order.assignments << ',' << order.status << ','
            << order.note << '\n';
    }
}

void write_allocations_csv(std::ostream& out, const OrderPlan&, const OrderRun& run) {
    format_numeric(out);
    out << "begin_us,end_us,kind,destination,order,reason,volume_L,mass_mg,assay_mg_per_L,"
           "order_cumulative_L\n";
    for (const auto& row : run.assignments) {
        out << row.begin << ',' << row.end << ','
            << (row.kind == AssignmentKind::order ? "order" : "bypass") << ',' << row.destination <<
            ',' << row.order << ',';
        if (row.kind == AssignmentKind::order) {
            out << "qualified";
        } else {
            out << bypass_reason_name(row.reason);
        }
        out << ',' << row.volume << ',' << row.mass << ',' << row.assay << ',';
        if (row.kind == AssignmentKind::order) {
            out << row.order_cumulative;
        }
        out << '\n';
    }
}

void write_decisions_csv(std::ostream& out, const OrderPlan&, const OrderRun& run) {
    format_numeric(out);
    out << "begin_us,end_us,assay_mg_per_L,order,priority,time_active,quality_ok,quota_ok,"
           "quota_before_L,allocated_volume_L,allocated_mass_mg,outcome\n";
    for (const auto& gate : run.gates) {
        out << gate.begin << ',' << gate.end << ',' << gate.assay << ',' << gate.order << ','
            << gate.priority << ',' << (gate.time_ok ? 1 : 0) << ','
            << (gate.quality_ok ? 1 : 0) << ',' << (gate.quota_ok ? 1 : 0) << ','
            << gate.quota_before << ',' << gate.allocated_volume << ',' << gate.allocated_mass << ','
            << gate.outcome << '\n';
    }
}

void write_switches_csv(std::ostream& out, const OrderPlan&, const OrderRun& run) {
    format_numeric(out);
    out << "type,time_us,detail,volume_L,mass_mg\n";
    for (const auto& switch_record : run.switches) {
        out << switch_record.type << ',' << switch_record.time_us << ',' << switch_record.detail
            << ',' << switch_record.volume << ',' << switch_record.mass << '\n';
    }
}

void write_route_inventory_csv(std::ostream& out, const OrderPlan&, const OrderRun& run) {
    format_numeric(out);
    out << "line,role,cells,cell_volume_L,before_mg,after_mg,in_mg,out_mg,residual_mg,"
           "routed_volume_L,outlet_volume_L,final_assay_mg_per_L\n";
    for (const auto& line : run.lines) {
        const double cell_volume = line.spec.litres / static_cast<double>(line.spec.cells);
        const double final_assay = line.spec.litres > 0 ? line.after_mass / line.spec.litres : 0.0;
        out << line.spec.name << ',' << line.role << ',' << line.spec.cells << ',' << cell_volume
            << ',' << line.before_mass << ',' << line.after_mass << ',' << line.in_mass << ','
            << line.out_mass << ',' << line.residual() << ',' << line.routed_volume << ','
            << line.outlet_volume << ',' << final_assay << '\n';
    }
}

void write_route_balance_csv(std::ostream& out, const OrderPlan&, const OrderRun& run) {
    format_numeric(out);
    out << "destination,kind,reason,volume_L,mass_mg,share_of_inflow\n";
    auto share = [&](long double volume) {
        return run.inflow_volume > 0 ? volume / run.inflow_volume : 0.0L;
    };
    for (const auto& order : run.orders) {
        out << order.spec.name << ",order,qualified," << order.received.volume << ','
            << order.received.mass << ',' << share(order.received.volume) << '\n';
    }
    // Mass per bypass reason is recovered from the immutable assignment ledger.
    long double idle_mass = 0, quality_mass = 0, quota_mass = 0;
    for (const auto& row : run.assignments) {
        if (row.kind != AssignmentKind::bypass) {
            continue;
        }
        if (row.reason == BypassReason::no_active_order) {
            idle_mass += row.mass;
        } else if (row.reason == BypassReason::quality_over_limit) {
            quality_mass += row.mass;
        } else if (row.reason == BypassReason::quota_exhausted) {
            quota_mass += row.mass;
        }
    }
    const struct Bucket {
        const char* reason;
        long double volume;
        long double mass;
    } buckets[] = {{"no_active_order", run.bypass_idle_volume, idle_mass},
                   {"quality_over_limit", run.bypass_quality_volume, quality_mass},
                   {"quota_exhausted", run.bypass_quota_volume, quota_mass}};
    for (const auto& bucket : buckets) {
        if (bucket.volume != 0 || bucket.mass != 0) {
            out << "bypass,bypass," << bucket.reason << ',' << bucket.volume << ',' << bucket.mass
                << ',' << share(bucket.volume) << '\n';
        }
    }
    out << "incoming_total,stream,all_segments," << run.inflow_volume << ',' << run.inflow_mass
        << ",1\n";
}

void write_order_field_csv(std::ostream& out, const OrderPlan&, const OrderRun& run) {
    format_numeric(out);
    out << "end_us,line,cell,cell_fraction,concentration_mg_per_L\n";
    for (const auto& line : run.lines) {
        for (std::size_t cell = 0; cell < line.field.size(); ++cell) {
            out << run.horizon << ',' << line.spec.name << ',' << cell << ','
                << (cell + 0.5) / static_cast<double>(line.field.size()) << ',' << line.field[cell]
                << '\n';
        }
    }
}

void export_order_bundle(const fs::path& path, const OrderPlan& plan, const OrderRun& run) {
    Staging stage(path);
    const Member files[] = {
        {"orders.csv", write_orders_csv},
        {"allocations.csv", write_allocations_csv},
        {"decisions.csv", write_decisions_csv},
        {"switches.csv", write_switches_csv},
        {"inventory.csv", write_route_inventory_csv},
        {"balance.csv", write_route_balance_csv},
        {"field.csv", write_order_field_csv},
    };
    for (const auto& file : files) {
        std::ofstream out(stage.path() / file.name, std::ios::binary);
        out.exceptions(std::ios::failbit | std::ios::badbit);
        file.write(out, plan, run);
        out.close();
    }
    stage.commit();
}

}  // namespace handoff::orders
