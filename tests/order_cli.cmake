cmake_minimum_required(VERSION 3.16)
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
set(plan "${SOURCE}/fixtures/orders.plan")

function(order_run expected)
    execute_process(COMMAND "${PROGRAM}" ${ARGN}
        RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT status EQUAL expected)
        message(FATAL_ERROR "unexpected status ${status}\n${out}\n${err}")
    endif()
    set(out "${out}" PARENT_SCOPE)
    set(err "${err}" PARENT_SCOPE)
endfunction()

order_run(0 "${SOURCE}/fixtures/orders.plan" --check)
if(NOT out MATCHES "order-check cells=16 orders=2 routes=2 inflow_segments=4 horizon_us=4000000")
    message(FATAL_ERROR "order --check summary mismatch: ${out}")
endif()

order_run(0 "${plan}" "${WORK}/result")
if(NOT out MATCHES "order-run cells=16 orders=2 routes=2 steps=40 qualified=2/2")
    message(FATAL_ERROR "main order scenario summary mismatch: ${out}")
endif()
if(NOT out MATCHES "inflow_L=5" OR NOT out MATCHES "received_L=3.6" OR
   NOT out MATCHES "bypass_L=1.4" OR NOT out MATCHES "bypass_quality_L=1")
    message(FATAL_ERROR "order totals missing from run report: ${out}")
endif()

order_run(0 "${plan}" "${WORK}/second")
foreach(name orders.csv allocations.csv decisions.csv switches.csv inventory.csv balance.csv field.csv)
    file(SHA256 "${WORK}/result/${name}" left)
    file(SHA256 "${WORK}/second/${name}" right)
    if(NOT left STREQUAL right)
        message(FATAL_ERROR "different outcome on repeated order input for ${name}")
    endif()
endforeach()

file(READ "${WORK}/result/orders.csv" orders)
if(NOT orders MATCHES "alpha,1,200000,3200000,5,2.5,.*,received,ok" OR
   NOT orders MATCHES "beta,2,1500000,4000000,10,3,.*,received,ok")
    message(FATAL_ERROR "order dispositions not serialized")
endif()
file(READ "${WORK}/result/switches.csv" switches)
if(NOT switches MATCHES "order_open,200000," OR NOT switches MATCHES "order_close,3200000," OR
   NOT switches MATCHES "quota_exhausted," OR NOT switches MATCHES "route_change,")
    message(FATAL_ERROR "switch timeline lost configured or derived switching points")
endif()
file(READ "${WORK}/result/inventory.csv" inventory)
if(NOT inventory MATCHES "recv_line,receive,8,1," OR NOT inventory MATCHES "bypass_line,bypass,8,1,")
    message(FATAL_ERROR "both route inventories missing")
endif()
file(READ "${WORK}/result/balance.csv" balance)
if(NOT balance MATCHES "incoming_total,stream,all_segments")
    message(FATAL_ERROR "partition balance missing")
endif()

# The two demanded edge scenarios must run and report the expected dispositions.
order_run(0 "${SOURCE}/fixtures/orders-lowquota.plan" "${WORK}/low")
file(READ "${WORK}/low/orders.csv" low_orders)
if(NOT low_orders MATCHES "a_first,1,0,1000000,10,1,.*,4,received,ok" OR
   NOT low_orders MATCHES "b_second,2,0,1000000,10,100,.*,received,ok")
    message(FATAL_ERROR "low-quota cascade dispositions wrong:\n${low_orders}")
endif()
file(READ "${WORK}/low/switches.csv" low_switches)
if(NOT low_switches MATCHES "quota_exhausted,333333\\.333")
    message(FATAL_ERROR "low-quota fractional switch time missing")
endif()

order_run(0 "${SOURCE}/fixtures/orders-deadline.plan" "${WORK}/deadline")
file(READ "${WORK}/deadline/orders.csv" deadline_orders)
if(NOT deadline_orders MATCHES "early,1,0,500000,10,100,.*,received,ok" OR
   NOT deadline_orders MATCHES "late,1,1000000,2000000,10,100,.*,received,ok")
    message(FATAL_ERROR "async deadline dispositions wrong:\n${deadline_orders}")
endif()

# Publication contract: existing directories and pending reservations are honored.
order_run(1 "${plan}" "${WORK}/result")
if(NOT err MATCHES "already exists")
    message(FATAL_ERROR "duplicate order output must be rejected: ${err}")
endif()
file(MAKE_DIRECTORY "${WORK}/pending.incomplete")
file(WRITE "${WORK}/pending.incomplete/owner" "held")
order_run(1 "${plan}" "${WORK}/pending")
if(NOT err MATCHES "publication is pending" OR EXISTS "${WORK}/pending" OR
   NOT EXISTS "${WORK}/pending.incomplete/owner")
    message(FATAL_ERROR "order publication reservation was not respected")
endif()

# Malformed order plans fail before any output directory is published.
file(READ "${plan}" input)
string(REPLACE "order alpha 200000 3200000 5 2.5 1"
               "order alpha 200000 9000000 5 2.5 1" input "${input}")
set(broken "${WORK}/broken.plan")
file(WRITE "${broken}" "${input}")
order_run(1 "${broken}" "${WORK}/broken-out")
if(NOT err MATCHES "closes after the incoming stream ends" OR EXISTS "${WORK}/broken-out")
    message(FATAL_ERROR "bad order plan produced output: ${err}")
endif()
