# POM68K — Macintosh 68k emulator
# VERHILLE Arnaud — Copyright (C) 2026 — GPLv3 (see LICENSE)
#
# Stage S5: native040, direct040 with its runs compiled to host code
# (src/jit/backends/JitBackendNative040.inl, one emitter per host). Compiled
# only where Pom68kJitStage.cmake sets POM68K_JIT_NATIVE040 (an AArch64 or
# x86-64 target, not Windows), so its gates register there and are recorded
# absent elsewhere. The fuzz sets run with --batch, the engine charging
# direct instructions itself as the 68040 boards let it (a run needs it),
# and POM68K_JIT_HOT=1, a run compiled at its first visit; the plain set
# compares at 200 points a program, where a flag a run got wrong is still
# visible. The locksteps are direct040's, on the same boards and settings.
if(POM68K_JIT_NATIVE040)
    # --ext: the wider templates (BSR/JSR to a subroutine and its RTS, JMP,
    # MOVE16), under the MMU (the data ATC counter's steps): the locksteps
    # compile too few runs to reach them
    add_test(NAME jit_program_fuzz_040_native040_test COMMAND jit_program_fuzz --model 40 --batch --ext --mmu --slices 200 --seeds 1000)
    # --smc: stores into the program, a run's own words among them; trace
    # (no run is entered under T0/T1) and save states
    add_test(NAME jit_program_fuzz_040_native040_smc_test COMMAND jit_program_fuzz --model 40 --batch --smc --tracebit --savestate --seeds 1000)
    # timed interrupts (the deadline handler inside a run, the IPL sampled
    # after a BFxxx Dn's charge), the MMU, --ext, A-line traps; --ticks: a
    # device that rings in the middle of runs, which go on after it
    add_test(NAME jit_program_fuzz_040_native040_modes_test COMMAND jit_program_fuzz --model 40 --batch
             --irq-timed --ticks --mmu --ext --aline --slices 200 --seeds 600)
    set_tests_properties(jit_program_fuzz_040_native040_test jit_program_fuzz_040_native040_smc_test
                         jit_program_fuzz_040_native040_modes_test PROPERTIES
                         LABELS "jit;unit" TIMEOUT 300 ENVIRONMENT "POM68K_JIT_BACKEND=native040;POM68K_JIT_HOT=1")
    # On the x86-64 host (2026-12-18) the plain set took 455-463 s in the
    # plain build and 375 s in the release one beside a tier (direct040 on
    # the same set 462 s: the time is the reference's and the harness's);
    # the modes set 495 s at ctest -j3 and 853 s at -j8, the plain one past
    # 900 s beside a second ctest: twice the worst seen
    set_tests_properties(jit_program_fuzz_040_native040_test jit_program_fuzz_040_native040_modes_test
                         PROPERTIES TIMEOUT 1800)
    # --debt: a cycle debt set at slice boundaries, so a run's charge takes
    # its stalled path (chargeSlow()), which no 68040 charge reaches alone;
    # the set fails unless a run took it. --irq-timed: its deadline verdict.
    # 100 seeds: 28 s alone, 205 s beside asset-none at ctest -j6 (each
    # slice boundary compares two 16 MB memories; 300 seeds went past
    # 600 s there); 1 800 s as its siblings, tiers run at -j12
    add_test(NAME jit_program_fuzz_040_native040_debt_test COMMAND jit_program_fuzz --model 40 --batch --debt
             --irq-timed --slices 200 --seeds 100)
    set_tests_properties(jit_program_fuzz_040_native040_debt_test PROPERTIES LABELS "jit;unit" TIMEOUT 1800
                         ENVIRONMENT "POM68K_JIT_BACKEND=native040;POM68K_JIT_HOT=1")
    # --fullext: full-format operands, made by the runs
    # (JitBackendNativeAux.inl) or stepped by direct040; the set fails
    # unless direct040 formed some
    add_test(NAME jit_program_fuzz_040_native040_fullext_test COMMAND jit_program_fuzz --model 40 --batch --fullext
             --ext --mmu --slices 200 --seeds 200)
    set_tests_properties(jit_program_fuzz_040_native040_fullext_test PROPERTIES LABELS "jit;unit" TIMEOUT 1800
                         ENVIRONMENT "POM68K_JIT_BACKEND=native040;POM68K_JIT_HOT=1")
    # --splitpage: a device window inside a RAM page (two spans), the
    # probe's page table and the runs' own data TLB both in front of it
    add_test(NAME jit_program_fuzz_040_native040_splitpage_test COMMAND jit_program_fuzz --model 40 --batch
             --splitpage --ext --seeds 3000)
    set_tests_properties(jit_program_fuzz_040_native040_splitpage_test PROPERTIES LABELS "jit;unit" TIMEOUT 300
                         ENVIRONMENT "POM68K_JIT_BACKEND=native040;POM68K_JIT_HOT=1")
    # --codebytes: an 8 KiB code buffer (two or three runs), so that
    # compileRun finds it full and drops every run, and on x86-64 places the
    # shared prologue and tails again (commons()); the set fails unless it
    # did. 7 s alone on the x86-64 host (2026-12-23) and on the M4, 67 s there
    # under the whole-RAM compare (FUZZ_FULL_COMPARE=1), which a loaded host
    # took past 120 s and Windows always does, past 300 s; a drop that forgets the shared code crashes within its
    # first seeds
    add_test(NAME jit_program_fuzz_040_native040_tinybuf_test COMMAND jit_program_fuzz --model 40 --batch
             --codebytes 8192 --ext --mmu --slices 50 --seeds 3000)
    set_tests_properties(jit_program_fuzz_040_native040_tinybuf_test PROPERTIES LABELS "jit;unit" TIMEOUT 1800
                         ENVIRONMENT "POM68K_JIT_BACKEND=native040;POM68K_JIT_HOT=1")
    add_test(NAME jit_lockstep_native040_test COMMAND jit_lockstep_test WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(jit_lockstep_native040_test PROPERTIES ENVIRONMENT "POM68K_JIT_BACKEND=native040" TIMEOUT 1800)
    foreach(board IN ITEMS duo280 q700)
        add_test(NAME jit_lockstep_board_${board}_native040_test COMMAND jit_lockstep_board_test ${board} 2000000
                 WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
        set_tests_properties(jit_lockstep_board_${board}_native040_test PROPERTIES
                             ENVIRONMENT "POM68K_JIT_BACKEND=native040;POM68K_JIT_LOCKSTEP_JITTER=600"
                             LABELS "jit;m040" TIMEOUT 1800)
    endforeach()
else()
    # (the rows of cmake/pom68k_jit_gates.tsv)
    string(APPEND pom68k_absent_gates
        "jit_program_fuzz_040_native040_test\tunit,jit,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_040_native040_smc_test\tunit,jit,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_040_native040_modes_test\tunit,jit,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_040_native040_debt_test\tunit,jit,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_040_native040_fullext_test\tunit,jit,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_040_native040_splitpage_test\tunit,jit,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_040_native040_tinybuf_test\tunit,jit,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_lockstep_native040_test\tunit,jit,asset-required,host-native,scope-engine,tier-full\n"
        "jit_lockstep_board_duo280_native040_test\tunit,jit,m040,asset-required,host-native,scope-engine,tier-full\n"
        "jit_lockstep_board_q700_native040_test\tunit,jit,m040,asset-required,host-native,scope-engine,tier-full\n")
endif()
# Stage S6b: native030, the 68030's runs (JitBackendNative030.inl), on
# native040's hosts. The directed gate: each situation a run must reproduce or refuse,
# slices and deadlines swept over every clock value (asset-free). It asks
# for its backend itself.
if(POM68K_JIT_NATIVE040)
    add_executable(jit_run030_test tests/jit_run030_test.cpp)
    target_link_libraries(jit_run030_test PRIVATE pom68k_core)
    add_test(NAME jit_run030_test COMMAND jit_run030_test)
    # (past 300 s under the nightly's sanitizers, run 52280475389)
    set_tests_properties(jit_run030_test PROPERTIES LABELS "jit;m030;unit" TIMEOUT 1800)
    # Wait loops on a device register made in one step (JitPollSkip.h), 030 and 040
    add_executable(jit_poll_skip_test tests/jit_poll_skip_test.cpp)
    target_link_libraries(jit_poll_skip_test PRIVATE pom68k_core)
    add_test(NAME jit_poll_skip_test COMMAND jit_poll_skip_test)
    set_tests_properties(jit_poll_skip_test PROPERTIES LABELS "jit;m030;m040;unit" TIMEOUT 1800)
    # Random programs with the instruction cache on (--icache), FUZZ_CACR_FLUSH=0
    # as on the V8 boards, whose CACR writes flush nothing
    add_test(NAME jit_program_fuzz_030_native030_test COMMAND jit_program_fuzz --model 30 --batch --icache
             --slices 200 --seeds 1000)
    add_test(NAME jit_program_fuzz_030_native030_smc_test COMMAND jit_program_fuzz --model 30 --batch --icache
             --smc --tracebit --savestate --seeds 1000)
    add_test(NAME jit_program_fuzz_030_native030_modes_test COMMAND jit_program_fuzz --model 30 --batch --icache
             --irq-timed --ticks --mmu --ext --aline --seeds 1000)
    add_test(NAME jit_program_fuzz_030_native030_debt_test COMMAND jit_program_fuzz --model 30 --batch --icache
             --debt --irq-timed --seeds 500)
    add_test(NAME jit_program_fuzz_030_native030_mmu_test COMMAND jit_program_fuzz --model 30 --batch --icache
             --mmu --mmupage --mmuprot --mmutt --seeds 1000)
    add_test(NAME jit_program_fuzz_030_native030_tinybuf_test COMMAND jit_program_fuzz --model 30 --batch --icache
             --codebytes 8192 --seeds 1000)
    # (seed 200717: a jump's link into a run that writes, the data cache frozen)
    add_test(NAME jit_program_fuzz_030_native030_ext_test COMMAND jit_program_fuzz --model 30 --batch --icache
             --ext --ext2 --slices 60 --first 201000 --seeds 1000 --extra 200717)
    set_tests_properties(jit_program_fuzz_030_native030_test
                         jit_program_fuzz_030_native030_ext_test
                         jit_program_fuzz_030_native030_smc_test
                         jit_program_fuzz_030_native030_modes_test
                         jit_program_fuzz_030_native030_debt_test
                         jit_program_fuzz_030_native030_mmu_test
                         jit_program_fuzz_030_native030_tinybuf_test PROPERTIES
                         LABELS "jit;m030;unit" TIMEOUT 600
                         ENVIRONMENT "POM68K_JIT_BACKEND=native030;POM68K_JIT_HOT=1;FUZZ_CACR_FLUSH=0")
    add_test(NAME jit_lockstep_030_native030_test COMMAND jit_lockstep_030_test 120000
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(jit_lockstep_030_native030_test PROPERTIES LABELS "jit;m030;unit" TIMEOUT 1800
                         ENVIRONMENT "POM68K_JIT_BACKEND=native030;POM68K_JIT_HOT=1;POM68K_JIT_LOCKSTEP_BUDGET=8192;POM68K_JIT_LOCKSTEP_FINE_AT=110000")
    # The FPU's instructions in the runs (JitBackendNativeFpu.inl), and their
    # arithmetic (JitFpu.h) against Moira's
    add_executable(jit_fpu_test tests/jit_fpu_test.cpp)
    target_link_libraries(jit_fpu_test PRIVATE pom68k_core)
    add_test(NAME jit_fpu_test COMMAND jit_fpu_test)
    set_tests_properties(jit_fpu_test PROPERTIES LABELS "jit;m030;m040;unit" TIMEOUT 1800)
    add_test(NAME jit_program_fuzz_030_native030_fpu_test COMMAND jit_program_fuzz --model 30 --batch --icache
             --fpmem --fullext --mmu --seeds 1500)
    add_test(NAME jit_program_fuzz_030_native030_fpexc_test COMMAND jit_program_fuzz --model 30 --batch --icache
             --fpmem --fpexc --smc --savestate --irq-timed --slices 100 --seeds 500)
    set_tests_properties(jit_program_fuzz_030_native030_fpu_test jit_program_fuzz_030_native030_fpexc_test PROPERTIES
                         LABELS "jit;m030;unit" TIMEOUT 600
                         ENVIRONMENT "POM68K_JIT_BACKEND=native030;POM68K_JIT_HOT=1;FUZZ_CACR_FLUSH=0")
    add_test(NAME jit_program_fuzz_040_native040_fpu_test COMMAND jit_program_fuzz --model 40 --batch
             --fpmem --fullext --mmu --seeds 1500)
    add_test(NAME jit_program_fuzz_040_native040_fpexc_test COMMAND jit_program_fuzz --model 40 --batch
             --fpmem --fpexc --smc --savestate --irq-timed --slices 100 --seeds 500)
    set_tests_properties(jit_program_fuzz_040_native040_fpu_test jit_program_fuzz_040_native040_fpexc_test PROPERTIES
                         LABELS "jit;m040;unit" TIMEOUT 600
                         ENVIRONMENT "POM68K_JIT_BACKEND=native040;POM68K_JIT_HOT=1")
    # Each other 68030 board's deadline and memory map under it
    foreach(board IN ITEMS iici lc3 iivx pb170 pb180 duo230 se30 iifx)
        add_test(NAME jit_lockstep_board_${board}_native030_test COMMAND jit_lockstep_board_test ${board} 2000000
                 WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
        set_tests_properties(jit_lockstep_board_${board}_native030_test PROPERTIES
                             ENVIRONMENT "POM68K_JIT_BACKEND=native030;POM68K_JIT_LOCKSTEP_JITTER=600"
                             LABELS "jit;m030" TIMEOUT 1800)
    endforeach()
else()
    string(APPEND pom68k_absent_gates
        "jit_run030_test\tunit,jit,m030,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_poll_skip_test\tunit,jit,m030,m040,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_030_native030_test\tunit,jit,m030,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_030_native030_smc_test\tunit,jit,m030,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_030_native030_modes_test\tunit,jit,m030,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_030_native030_debt_test\tunit,jit,m030,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_030_native030_mmu_test\tunit,jit,m030,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_030_native030_ext_test\tunit,jit,m030,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_030_native030_tinybuf_test\tunit,jit,m030,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_fpu_test\tunit,jit,m030,m040,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_030_native030_fpu_test\tunit,jit,m030,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_030_native030_fpexc_test\tunit,jit,m030,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_040_native040_fpu_test\tunit,jit,m040,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_program_fuzz_040_native040_fpexc_test\tunit,jit,m040,asset-none,host-native,scope-engine,tier-daily\n"
        "jit_lockstep_030_native030_test\tunit,jit,m030,asset-required,host-native,scope-engine,tier-full\n"
        "jit_lockstep_board_iici_native030_test\tunit,jit,m030,asset-required,host-native,scope-engine,tier-full\n"
        "jit_lockstep_board_lc3_native030_test\tunit,jit,m030,asset-required,host-native,scope-engine,tier-full\n"
        "jit_lockstep_board_iivx_native030_test\tunit,jit,m030,asset-required,host-native,scope-engine,tier-full\n"
        "jit_lockstep_board_pb170_native030_test\tunit,jit,m030,asset-required,host-native,scope-engine,tier-full\n"
        "jit_lockstep_board_pb180_native030_test\tunit,jit,m030,asset-required,host-native,scope-engine,tier-full\n"
        "jit_lockstep_board_duo230_native030_test\tunit,jit,m030,asset-required,host-native,scope-engine,tier-full\n"
        "jit_lockstep_board_se30_native030_test\tunit,jit,m030,asset-required,host-native,scope-engine,tier-full\n"
        "jit_lockstep_board_iifx_native030_test\tunit,jit,m030,asset-required,host-native,scope-engine,tier-full\n")
endif()
