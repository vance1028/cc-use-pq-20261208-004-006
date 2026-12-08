cmake_minimum_required(VERSION 3.16)
# Orders large-grid acceptance: the representative 262144-cell shared branch
# runs under the ordinary build with an 80 MiB VmHWM budget and under ASan,
# where every pinned switching time point must survive the event-cut engine.
if(NOT DEFINED RELEASE OR NOT DEFINED ASAN OR NOT DEFINED INPUT OR NOT DEFINED OUTPUT)
    message(FATAL_ERROR "Specify RELEASE, ASAN, INPUT and OUTPUT")
endif()
file(MAKE_DIRECTORY "${OUTPUT}")

execute_process(COMMAND "${RELEASE}" "${INPUT}" "${OUTPUT}/release" --peak-rss
    RESULT_VARIABLE release_status OUTPUT_VARIABLE release_report ERROR_VARIABLE release_err TIMEOUT 120)
if(NOT release_status EQUAL 0 OR NOT release_report MATCHES
   "order-run cells=262272 orders=2 routes=2 steps=10 qualified=2/2")
    message(FATAL_ERROR "order grid release failed: ${release_status}\n${release_report}\n${release_err}")
endif()
if(NOT release_report MATCHES "peak_rss_KiB=([0-9]+)" OR CMAKE_MATCH_1 GREATER 81920)
    message(FATAL_ERROR "order grid release memory budget exceeded or unavailable:\n${release_report}")
endif()
message(STATUS "release ${release_report}")
message(STATUS "release peak_rss_KiB=${CMAKE_MATCH_1} (budget 81920)")

execute_process(COMMAND "${ASAN}" "${INPUT}" "${OUTPUT}/asan"
    RESULT_VARIABLE asan_status OUTPUT_VARIABLE asan_report ERROR_VARIABLE asan_err TIMEOUT 180)
if(NOT asan_status EQUAL 0 OR NOT asan_report MATCHES
   "order-run cells=262272 orders=2 routes=2 steps=10 qualified=2/2")
    message(FATAL_ERROR "order grid ASan failed: ${asan_status}\n${asan_report}\n${asan_err}")
endif()
message(STATUS "asan ${asan_report}")

file(READ "${OUTPUT}/release/switches.csv" release_switches)
file(READ "${OUTPUT}/asan/switches.csv" asan_switches)
file(READ "${OUTPUT}/asan/inventory.csv" asan_inventory)
foreach(needle "order_open,100000," "order_open,250000," "inflow_boundary,400000,"
        "quota_exhausted,522222\\." "route_change,400000," "inflow_boundary,900000,"
        "order_close,1500000," "order_close,1600000,")
    if(NOT asan_switches MATCHES "${needle}")
        message(FATAL_ERROR "ASan switch timeline missing ${needle}\n${asan_switches}")
    endif()
    if(NOT release_switches MATCHES "${needle}")
        message(FATAL_ERROR "release switch timeline missing ${needle}")
    endif()
endforeach()
if(NOT asan_inventory MATCHES "grid_branch,branch,262144,1," OR
   NOT asan_inventory MATCHES "recv_route,receive,64,1," OR
   NOT asan_inventory MATCHES "bypass_route,bypass,64,1,")
    message(FATAL_ERROR "large grid branch or route inventories missing under ASan")
endif()
file(READ "${OUTPUT}/asan/orders.csv" asan_orders)
if(NOT asan_orders MATCHES "grid_one,1,100000,1500000,10,0\\.5,.*,received,ok" OR
   NOT asan_orders MATCHES "grid_two,2,250000,1600000,10,100,.*,received,ok")
    message(FATAL_ERROR "grid order dispositions wrong under ASan:\n${asan_orders}")
endif()
message(STATUS "order grid RSS and ASan switching checks passed")
