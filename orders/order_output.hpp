#pragma once
#include "orders/order.hpp"

namespace handoff::orders {

void export_order_bundle(const std::filesystem::path& path, const OrderPlan& plan,
                         const OrderRun& run);
void write_orders_csv(std::ostream& out, const OrderPlan& plan, const OrderRun& run);
void write_allocations_csv(std::ostream& out, const OrderPlan& plan, const OrderRun& run);
void write_decisions_csv(std::ostream& out, const OrderPlan& plan, const OrderRun& run);
void write_switches_csv(std::ostream& out, const OrderPlan& plan, const OrderRun& run);
void write_route_inventory_csv(std::ostream& out, const OrderPlan& plan, const OrderRun& run);
void write_route_balance_csv(std::ostream& out, const OrderPlan& plan, const OrderRun& run);
void write_order_field_csv(std::ostream& out, const OrderPlan& plan, const OrderRun& run);

}  // namespace handoff::orders
