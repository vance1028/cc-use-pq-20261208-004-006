#pragma once
#include "operation/run.hpp"

namespace handoff {

void export_bundle(const std::filesystem::path& path, const Plan& plan, const RunSummary& run);
void write_receipts(std::ostream& out, const Plan& plan, const RunSummary& run);
void write_inventory(std::ostream& out, const Plan& plan, const RunSummary& run);
void write_terminals(std::ostream& out, const Plan& plan, const RunSummary& run);
void write_junctions(std::ostream& out, const Plan& plan, const RunSummary& run);
void write_concentration(std::ostream& out, const Plan& plan, const RunSummary& run);

}
