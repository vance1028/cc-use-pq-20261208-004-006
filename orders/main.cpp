#include "orders/order_cli.hpp"

#include <iostream>
#include <stdexcept>

int main(int argc, char** argv) {
    try {
        const auto args = handoff::orders::parse_cli(argc, argv);
        handoff::orders::execute_cli(args);
        return 0;
    } catch (const std::invalid_argument& error) {
        std::cerr << error.what() << '\n';
        std::cerr << "Usage: order-handoff ORDER_PLAN OUTPUT [--peak-rss]\n"
                     "       order-handoff ORDER_PLAN --check\n";
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "order-handoff: " << error.what() << '\n';
        return 1;
    }
}
