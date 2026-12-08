#pragma once
#include <filesystem>

namespace handoff::orders {

struct CliArgs {
    std::filesystem::path plan;
    std::filesystem::path destination;
    bool check_only{};
    bool memory{};
};

CliArgs parse_cli(int argc, char** argv);
void execute_cli(const CliArgs& args);

}  // namespace handoff::orders
