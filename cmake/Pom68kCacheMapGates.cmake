# 68030 cache inhibition on the Macintosh boards (docs/CACHE_BUS_030.md).
# Board level, asset-free: every 68030 profile answers CIIN negated (§ 2);
# the core half is icache020_test's checkCiin030.
add_executable(ciin_board_test tests/ciin_board_test.cpp)
target_link_libraries(ciin_board_test PRIVATE pom68k_core)
add_test(NAME ciin_board_test COMMAND ciin_board_test)

# Bus port per board and region (docs/CACHE_BUS_030.md § 5): each memory
# class's busPort() against tests/bus_port_board.tsv; rows where the model
# differs from the hardware are listed, not failed. Core half: icache020_test.
add_executable(bus_port_board_test tests/bus_port_board_test.cpp)
target_link_libraries(bus_port_board_test PRIVATE pom68k_core)
add_test(NAME bus_port_board_test COMMAND bus_port_board_test
         ${CMAKE_CURRENT_SOURCE_DIR}/tests/bus_port_board.tsv)

# /CDIS on the GLUE boards (docs/CACHE_BUS_030.md § 3): MacIIMemory relays
# VIA2 PB0 to the CPU pin; the core half is icache020_test's checkCdis. Runs
# from the source tree: it also checks that no other board calls setCDIS().
add_executable(glue_cdis_test tests/glue_cdis_test.cpp)
target_link_libraries(glue_cdis_test PRIVATE pom68k_core)
add_test(NAME glue_cdis_test COMMAND glue_cdis_test
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# What each 68030 ROM + System leaves cachable, measured at the Finder
# (tests/CacheInhibitProbe.h, docs/CACHE_BUS_030.md § 4.3): the boot etalon
# of the profile, with POM68K_TEST_CIMAP=<slug>, reads TC/CRP/SRP/TT0/TT1/CACR,
# resolves every logical page for supervisor and user data reads, and checks
# the pinned table, the I/O-never-cachable invariant and a VIA1 coherence
# read. `mode` 0 = the board's own PRAM; 24/32 = forced through PRAM $8A.
function(pom68k_cimap slug mode binary)
    cmake_parse_arguments(CM "" "" "ARGS;ENV" ${ARGN})
    if(mode EQUAL 0)
        set(name ${slug}_cimap_etalon)
    else()
        set(name ${slug}_cimap${mode}_etalon)
    endif()
    add_test(NAME ${name} COMMAND ${binary} ${CM_ARGS}
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    set(env POM68K_TEST_CIMAP=${slug} ${CM_ENV})
    if(NOT mode EQUAL 0)
        list(APPEND env POM68K_TEST_CIMAP_MODE=${mode})
    endif()
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "${env}" TIMEOUT 1800)
endfunction()

foreach(slug iifx iici iisi lcii classic2 cclassic mactv lc3 lc3plus lc520 lc550
             cclassic2 iivx se30 duo230)
    pom68k_cimap(${slug} 0 ${slug}_boot_etalon)
endforeach()
pom68k_cimap(iix  0 iix_boot_etalon)
pom68k_cimap(iicx 0 iix_boot_etalon ENV POM68K_IICX=1)
pom68k_cimap(iivi 0 iivx_boot_etalon ENV POM68K_IIVI=1)
foreach(model duo210 duo250 duo270c pb150)
    pom68k_cimap(${model} 0 duo230_boot_etalon ENV POM68K_DUO_MODEL=${model})
endforeach()
foreach(model pb140 pb145 pb145b pb170 pb160 pb165 pb180 pb165c pb180c)
    pom68k_cimap(${model} 0 pb140_boot_etalon ARGS --${model})
endforeach()
# The other addressing mode, where the System offers it and the board takes a
# PRAM write before the boot. Not here: the GLUE boards (System 6.0.7, and the
# 97221136 ROM is not 32-bit clean) and the MSC boards (their PRAM lives in
# the PG&E MCU's memory, XPRAM $8A unmapped there: docs/CACHE_BUS_030.md § 4.3).
foreach(slug iifx iisi lcii classic2 cclassic mactv lc3 lc3plus lc520 lc550 cclassic2 iivx)
    pom68k_cimap(${slug} 32 ${slug}_boot_etalon)
endforeach()
pom68k_cimap(iivi 32 iivx_boot_etalon ENV POM68K_IIVI=1)
foreach(model pb140 pb145 pb145b pb170 pb160 pb165 pb180 pb165c pb180c)
    pom68k_cimap(${model} 32 pb140_boot_etalon ARGS --${model})
endforeach()
pom68k_cimap(iici 24 iici_boot_etalon)
