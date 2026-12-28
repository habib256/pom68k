# Staged admission of the JIT gates (TODO.md § Phase 2).
# Included by Pom68kGatePolicy.cmake right after it reads the registered
# tests into pom68k_tests, and before any label, tier list or manifest is
# derived: a held gate must not reach any of them.
# ── Staged JIT admission ─────────────────────────────────────────────
# The JIT comes back on Dirk Hoffmann's core one stage at a time (TODO.md
# § Phase 2), and until 2026-12-03 its gates were all-or-nothing: one
# POM68K_JIT switch registered the 106 rows of pom68k_jit_gates.tsv or none.
# A stage that makes twelve gates green would have turned the tier red on
# the ninety-four it does not claim, and a red tier that is "expected" stops
# being read.
#
# cmake/pom68k_jit_admitted.tsv names the gates a stage has made green. A
# POM68K_JIT=ON configure registers those; every other row is HELD: DISABLED
# (ctest prints "Not Run (Disabled)", so the hold is visible in every run),
# out of the roster and the manifest, and recorded in the absent roster with
# its labels, exactly as when the engine is compiled out. Admitting a gate is
# one row in that file, in the commit whose run made it green.
#
# POM68K_JIT_GATES=all is the bring-up view: every JIT gate registered, for
# the stage in progress. It is not a configuration to record a tier from.
#
# The admitted list is validated on EVERY configure, POM68K_JIT=OFF
# included, so a renamed or mistyped gate breaks the configure today and
# not on the day the engine returns.
set(POM68K_JIT_GATES "admitted" CACHE STRING
    "JIT gates a POM68K_JIT=ON configure registers: admitted | all")
set_property(CACHE POM68K_JIT_GATES PROPERTY STRINGS admitted all)
if(NOT POM68K_JIT_GATES STREQUAL "admitted" AND
   NOT POM68K_JIT_GATES STREQUAL "all")
    message(FATAL_ERROR "Unknown POM68K_JIT_GATES='${POM68K_JIT_GATES}'; "
                        "expected admitted or all")
endif()
set(pom68k_jit_union "")
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/pom68k_jit_gates.tsv pom68k_jit_rows)
foreach(row IN LISTS pom68k_jit_rows)
    if(row MATCHES "^([^#\t][^\t]*)\t([^\t]*)$")
        list(APPEND pom68k_jit_union "${CMAKE_MATCH_1}")
        set(pom68k_jit_row_${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
    endif()
endforeach()
set(pom68k_jit_admitted "")
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/pom68k_jit_admitted.tsv
     pom68k_jit_admitted_rows)
foreach(row IN LISTS pom68k_jit_admitted_rows)
    if(row MATCHES "^#" OR row STREQUAL "")
        continue()
    endif()
    if(NOT row MATCHES "^([^\t ]+)\t(S[0-9][0-9a-z]*)\t([^\t ]+)$")
        message(FATAL_ERROR
            "cmake/pom68k_jit_admitted.tsv: malformed row '${row}'; expected "
            "<gate><TAB><stage S1, S2a, ...><TAB><evidence, no spaces>")
    endif()
    if(NOT CMAKE_MATCH_1 IN_LIST pom68k_jit_union)
        message(FATAL_ERROR
            "cmake/pom68k_jit_admitted.tsv admits '${CMAKE_MATCH_1}', which "
            "is not a row of cmake/pom68k_jit_gates.tsv")
    endif()
    if(CMAKE_MATCH_1 IN_LIST pom68k_jit_admitted)
        message(FATAL_ERROR
            "cmake/pom68k_jit_admitted.tsv admits '${CMAKE_MATCH_1}' twice")
    endif()
    list(APPEND pom68k_jit_admitted "${CMAKE_MATCH_1}")
endforeach()
set(pom68k_jit_held "")
if(POM68K_JIT AND POM68K_JIT_GATES STREQUAL "admitted")
    foreach(t IN LISTS pom68k_tests)
        if(t IN_LIST pom68k_jit_union AND NOT t IN_LIST pom68k_jit_admitted)
            list(APPEND pom68k_jit_held ${t})
            set_tests_properties(${t} PROPERTIES DISABLED TRUE)
            string(APPEND pom68k_absent_gates
                   "${t}\t${pom68k_jit_row_${t}}\n")
        endif()
    endforeach()
    if(pom68k_jit_held)
        list(REMOVE_ITEM pom68k_tests ${pom68k_jit_held})
    endif()
endif()
list(LENGTH pom68k_jit_union pom68k_jit_union_n)
list(LENGTH pom68k_jit_admitted pom68k_jit_admitted_n)
list(LENGTH pom68k_jit_held pom68k_jit_held_n)
message(STATUS "POM68K JIT gates: ${pom68k_jit_admitted_n} admitted of "
               "${pom68k_jit_union_n}, ${pom68k_jit_held_n} held on this "
               "configure (POM68K_JIT=${POM68K_JIT}, "
               "POM68K_JIT_GATES=${POM68K_JIT_GATES})")
# Stage S1: the engine and `threaded` run on jit::CpuSeam, and these five
# harnesses are still written against the fork's core (its register layout
# for the code generators, its 68040 cache model, its 68030 i-cache
# overlay). They do not compile, so they leave `all`; their gates cannot be
# admitted, and under POM68K_JIT_GATES=all they stay DISABLED instead of
# failing on a missing binary. A harness leaves this list in the commit
# that ports it.
set(pom68k_jit_unported_targets
    jit_asset_free_lockstep_test      # S4: pomJitLayout, the native doors
    jit_backend_parity_test           # S4: compiles both code generators
    jit_copyback_write_040_test       # S8: the 68040 cache model
    jit_store_guard_a64_test          # S4: the a64 generator
    jit_restart_write_030_test)       # S6: the 68030 restart phases
foreach(target IN LISTS pom68k_jit_unported_targets)
    if(TARGET ${target})
        set_target_properties(${target} PROPERTIES EXCLUDE_FROM_ALL TRUE)
    endif()
    foreach(t IN LISTS pom68k_jit_union)
        if(t MATCHES "^${target}" OR
           (target STREQUAL "jit_copyback_write_040_test" AND
            t MATCHES "^jit_copyback_"))
            if(t IN_LIST pom68k_jit_admitted)
                message(FATAL_ERROR
                    "cmake/pom68k_jit_admitted.tsv admits '${t}', whose "
                    "harness ${target} is not ported to jit::CpuSeam")
            endif()
            if(TEST ${t})
                set_tests_properties(${t} PROPERTIES DISABLED TRUE)
            endif()
        endif()
    endforeach()
endforeach()
# A tier list or a convenience target names only what is registered.
function(pom68k_drop_held var)
    set(kept ${${var}})
    if(pom68k_jit_held)
        list(REMOVE_ITEM kept ${pom68k_jit_held})
    endif()
    set(${var} "${kept}" PARENT_SCOPE)
endfunction()

# The gates that prove the portable engine on the 68030 name `threaded`:
# `auto` is native030 there on AArch64 (CHANGELOG 2026-12-28), which has its
# own (Pom68kJitNativeGates.cmake) and cannot enter a run where the rig gives
# no device deadline (the SST replays, the fuzz sets without --batch).
get_property(pom68k_threaded_030 DIRECTORY PROPERTY TESTS)
list(FILTER pom68k_threaded_030 INCLUDE REGEX
     "^(jit_program_fuzz_030_.*|jit_sst68030.*|cpu_vectors030_jit_test|jit_lockstep_030_(test|no_data_window_test)|jit_lockstep_board_lc3_test)$")
list(FILTER pom68k_threaded_030 EXCLUDE REGEX "native030|a64|x64")
foreach(t IN LISTS pom68k_threaded_030)
    set_property(TEST ${t} APPEND PROPERTY ENVIRONMENT "POM68K_JIT_BACKEND=threaded")
endforeach()
