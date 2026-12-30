# What a board announces of its devices' next event (src/EventBounds.h): one
# step to it and single cycles leave the same board, and the microcontrollers'
# own announcements (PIC1654S, M740, 68HC05 PG&E) are never late.
add_executable(event_bounds_test tests/event_bounds_test.cpp)
target_link_libraries(event_bounds_test PRIVATE pom68k_core)
add_test(NAME event_bounds_test COMMAND event_bounds_test)
set_tests_properties(event_bounds_test PROPERTIES LABELS "m030;m040;unit")
add_executable(mcu_bounds_test tests/mcu_bounds_test.cpp)
target_link_libraries(mcu_bounds_test PRIVATE pom68k_core)
add_test(NAME mcu_bounds_test COMMAND mcu_bounds_test)
set_tests_properties(mcu_bounds_test PROPERTIES LABELS "m030;unit")
add_executable(quadra_event_scheduler_test tests/quadra_event_scheduler_test.cpp)
target_link_libraries(quadra_event_scheduler_test PRIVATE pom68k_core)
add_test(NAME quadra_event_scheduler_test COMMAND quadra_event_scheduler_test)
set_tests_properties(quadra_event_scheduler_test PROPERTIES LABELS "m040;unit")
