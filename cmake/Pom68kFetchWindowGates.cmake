# Host-memory reads of the core (MOIRA_FETCH_WINDOW, fetchSpan()): the
# 68040's fetch window and the 68020/68030's cache fills.

# Queue patch 19: the 68040 fetch window against no window, instruction by
# instruction, on a test board and on the Quadra 605 map (asset-free).
add_executable(fetch_window040_test tests/fetch_window040_test.cpp)
target_link_libraries(fetch_window040_test PRIVATE pom68k_core)
add_test(NAME fetch_window040_test COMMAND fetch_window040_test)
set_tests_properties(fetch_window040_test PROPERTIES LABELS "m040;unit" TIMEOUT 300)

# Queue patch 25: the 68030's inline ATC hit against translate(), and the
# cache fills' page table on every 68020/68030 board (asset-free).
add_executable(fill_window030_test tests/fill_window030_test.cpp)
target_link_libraries(fill_window030_test PRIVATE pom68k_core)
add_test(NAME fill_window030_test COMMAND fill_window030_test)
set_tests_properties(fill_window030_test PROPERTIES LABELS "m030;unit" TIMEOUT 300)
