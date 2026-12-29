# Component, repository and shared-subsystem CTest registrations.
# Included by the repository root while POM68K_TESTS is enabled.
# A CPU test held against its known divergences (tests/known/<list>.txt,
# tools/known_failures.py): an unlisted failure fails the gate.
function(pom68k_known_test name target list)
    add_test(NAME ${name} COMMAND python3 tools/known_failures.py
             --known tests/known/${list}.txt -- $<TARGET_FILE:${target}>
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endfunction()

# Behavioural GUI gate: a real hidden GLFW/ImGui window renders three
# frames, switches CPU engine, writes a save state, closes through RAII
# and reaches the relaunch boundary. The wrapper uses Xvfb on headless
# Linux and reports an explicit CTest SKIP when the optional GUI target is
# absent; a missing window system can therefore never look like a pass.
if(TARGET POM68K)
    set(POM68K_GUI_SMOKE_EXE "$<TARGET_FILE:POM68K>")
else()
    set(POM68K_GUI_SMOKE_EXE
        "${CMAKE_CURRENT_BINARY_DIR}/POM68K-gui-not-built")
endif()
add_test(NAME gui_smoke_test
         COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_gui_smoke.sh"
                 "${POM68K_GUI_SMOKE_EXE}"
                 "${CMAKE_CURRENT_BINARY_DIR}/gui_smoke_report.txt"
                 "${CMAKE_CURRENT_BINARY_DIR}/gui-smoke-missing.rom")
set_tests_properties(gui_smoke_test PROPERTIES
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
                     SKIP_RETURN_CODE 77 TIMEOUT 60 RUN_SERIAL TRUE
                     LABELS "gui")
# The relaunch observed, not serialized: the first generation stages the
# DaynaPort card as the AppleTalk window's « Appliquer » does and really
# re-executes through processRelaunch(); the second generation, told apart
# by the `--daynaport=3` the relaunch line carries, attests the card the
# session sees and closes. Same wrapper, same SKIP rules (a GL surface).
add_test(NAME gui_relaunch_smoke_test
         COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_gui_smoke.sh"
                 "${POM68K_GUI_SMOKE_EXE}"
                 "${CMAKE_CURRENT_BINARY_DIR}/gui_relaunch_smoke_report.txt"
                 "${CMAKE_CURRENT_BINARY_DIR}/gui-smoke-missing.rom" relaunch)
set_tests_properties(gui_relaunch_smoke_test PROPERTIES
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
                     SKIP_RETURN_CODE 77 TIMEOUT 90 RUN_SERIAL TRUE
                     LABELS "gui")

# Session files end to end: the wrapper writes two `.pomsession` files with
# different media (paths with spaces and UTF-8, relative to the files); the
# first generation opens the second through the Session menu's openSession
# — a verbatim `--session=` relaunch — and really re-executes; each
# generation reports the session and media it came up with. Same wrapper,
# same SKIP rules (a GL surface).
add_test(NAME gui_session_smoke_test
         COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_gui_smoke.sh"
                 "${POM68K_GUI_SMOKE_EXE}"
                 "${CMAKE_CURRENT_BINARY_DIR}/gui_session_smoke_report.txt"
                 "${CMAKE_CURRENT_BINARY_DIR}/gui-smoke-missing.rom" session)
set_tests_properties(gui_session_smoke_test PROPERTIES
                     WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
                     SKIP_RETURN_CODE 77 TIMEOUT 90 RUN_SERIAL TRUE
                     LABELS "gui")

# The product windows without a window system: Dear ImGui's core compiled
# with its test-engine hooks (item labels and rectangles), a CPU rasteriser
# for the frames, the four window .cpp files by their real draw functions.
# Runs on every runner; gui_smoke_test above needs a GL surface and skips.
if(EXISTS "${IMGUI_DIR}/imgui.cpp")
    add_executable(gui_windows_test tests/gui_windows_test.cpp
        src/PeripheralWindow.cpp src/NetworkWindow.cpp src/DiskBays.cpp
        src/GuiEngineWindow.cpp src/DockLayout.cpp src/GuiMachineControls.cpp src/GuiTypingWindow.cpp src/GuiSerialWindow.cpp src/GuiDebuggerWindow.cpp src/GuiAbstractionWindow.cpp src/GuiRomWindow.cpp
        ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp
        ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp)
    target_include_directories(gui_windows_test PRIVATE ${IMGUI_DIR})
    target_compile_definitions(gui_windows_test PRIVATE IMGUI_ENABLE_TEST_ENGINE)
    target_link_libraries(gui_windows_test PRIVATE pom68k_core pom68k_app pom68k_roms)
    add_test(NAME gui_windows_test COMMAND gui_windows_test)
    # The machine window itself: the menu bar (GuiShellMenu.cpp), the screen
    # window with its mouse surface and keyboards (GuiScreen.h), the cabinet
    # mode and the CRT presets — driven headlessly on a fake machine.
    add_executable(gui_machine_window_test tests/gui_machine_window_test.cpp
        src/GuiShellMenu.cpp src/GuiSessionMenu.cpp src/GuiStartupWindow.cpp src/GuiMachineControls.cpp src/GuiTypingWindow.cpp src/GuiSerialWindow.cpp src/GuiDebuggerWindow.cpp src/GuiDisplayWindow.cpp
        src/PeripheralWindow.cpp src/NetworkWindow.cpp src/DiskBays.cpp
        src/GuiEngineWindow.cpp src/DockLayout.cpp src/GuiAbstractionWindow.cpp src/GuiRomWindow.cpp
        src/FloppySound.cpp src/miniaudio_impl.cpp
        ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp
        ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp)
    target_include_directories(gui_machine_window_test PRIVATE ${IMGUI_DIR})
    target_compile_definitions(gui_machine_window_test PRIVATE IMGUI_ENABLE_TEST_ENGINE)
    target_link_libraries(gui_machine_window_test PRIVATE pom68k_core pom68k_app pom68k_roms)
    # The session state carries the drive-sound players (miniaudio, loaded
    # at run time through dlopen): the same host libraries as the GUI.
    if(UNIX AND NOT APPLE)
        find_package(Threads REQUIRED)
        target_link_libraries(gui_machine_window_test PRIVATE ${CMAKE_DL_LIBS} Threads::Threads m)
    endif()
    add_test(NAME gui_machine_window_test COMMAND gui_machine_window_test)
    # The ROM Status window with its worker thread: fake scanner/fetcher,
    # the real fetch over a fake transport, the drop router. No network,
    # no ROM (tests/gui_rom_window_test.cpp).
    add_executable(gui_rom_window_test tests/gui_rom_window_test.cpp
        src/GuiRomWindow.cpp src/DiskBays.cpp src/DockLayout.cpp src/GuiMachineControls.cpp
        ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp
        ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp)
    target_include_directories(gui_rom_window_test PRIVATE ${IMGUI_DIR})
    target_compile_definitions(gui_rom_window_test PRIVATE IMGUI_ENABLE_TEST_ENGINE)
    target_link_libraries(gui_rom_window_test PRIVATE pom68k_core pom68k_app pom68k_roms)
    if(UNIX AND NOT APPLE)
        find_package(Threads REQUIRED)
        target_link_libraries(gui_rom_window_test PRIVATE Threads::Threads)
    endif()
    add_test(NAME gui_rom_window_test COMMAND gui_rom_window_test)
else()
    # Registered on every configure so the registry (STATUS.md, docs_test)
    # does not depend on whether setup_imgui.sh ran: without Dear ImGui the
    # gate soft-skips, and the census counts it as such.
    add_test(NAME gui_windows_test
             COMMAND ${CMAKE_COMMAND} -E echo
                     "SKIP: Dear ImGui absent (${IMGUI_DIR}) - run ./setup_imgui.sh")
    add_test(NAME gui_machine_window_test
             COMMAND ${CMAKE_COMMAND} -E echo
                     "SKIP: Dear ImGui absent (${IMGUI_DIR}) - run ./setup_imgui.sh")
    add_test(NAME gui_rom_window_test
             COMMAND ${CMAKE_COMMAND} -E echo
                     "SKIP: Dear ImGui absent (${IMGUI_DIR}) - run ./setup_imgui.sh")
endif()

# M1 gate: Moira boots the demo ROM through the real machine path.
add_executable(cpu_smoke tests/cpu_smoke.cpp)
target_link_libraries(cpu_smoke PRIVATE pom68k_core)
add_test(NAME cpu_smoke COMMAND cpu_smoke)

# M3 gate + dev tool: headless run → PPM screenshot.
add_executable(demo_screenshot tests/demo_screenshot.cpp)
target_link_libraries(demo_screenshot PRIVATE pom68k_core)
add_test(NAME demo_screenshot COMMAND demo_screenshot --frames 30)

# M4 gate: RAM/video contention budget vs GttMFH numbers.
add_executable(contention_test tests/contention_test.cpp)
target_link_libraries(contention_test PRIVATE pom68k_core)
add_test(NAME contention_test COMMAND contention_test)
# MacIIMemory's inline RAM read against the full GLUE map (synthetic ROM).
add_executable(macii_ram_read_test tests/macii_ram_read_test.cpp)
target_link_libraries(macii_ram_read_test PRIVATE pom68k_core)
add_test(NAME macii_ram_read_test COMMAND macii_ram_read_test)

# M4 gate: real-ROM boot to the blinking-? (soft-skips without a ROM).
add_executable(rom_boot_etalon tests/rom_boot_etalon.cpp)
target_link_libraries(rom_boot_etalon PRIVATE pom68k_core)
add_test(NAME rom_boot_etalon COMMAND rom_boot_etalon
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# M5 gate: GCR encode/decode roundtrip (independent MAME-ported decoder).
add_executable(gcr_test tests/gcr_test.cpp)
target_link_libraries(gcr_test PRIVATE pom68k_core)
add_test(NAME gcr_test COMMAND gcr_test)

# LLE floppy-write gate: IWM write engine (handshake/underrun) + GCR
# write-back — a harvested data field replayed through the write path
# must commit as the exact inverse of the read path.
add_executable(iwm_write_test tests/iwm_write_test.cpp)
target_link_libraries(iwm_write_test PRIVATE pom68k_core)
add_test(NAME iwm_write_test COMMAND iwm_write_test)

add_executable(iwm_read_test tests/iwm_read_test.cpp)
target_link_libraries(iwm_read_test PRIVATE pom68k_core)
add_test(NAME iwm_read_test COMMAND iwm_read_test)

# O6.7 gate: SWIM1 IWM/ISM personalities — 1-0-1-1 switch magic, param
# RAM, and ISM MFM read+write of 1.44 MB media through the cell engine.
add_executable(swim1_test tests/swim1_test.cpp)
target_link_libraries(swim1_test PRIVATE pom68k_core)
add_test(NAME swim1_test COMMAND swim1_test)

# Save states — the archive core every device chunk is built on:
# visit() round-trip, the pinned little-endian/LEB128 wire format, the
# zero-run codec (exactness AND the compression that keeps a 10 MB
# snapshot small), chunk walking, and clean refusal of truncated or
# corrupt input. No ROM or disk image needed.
add_executable(savestate_test tests/savestate_test.cpp)
target_link_libraries(savestate_test PRIVATE pom68k_core)
add_test(NAME savestate_test COMMAND savestate_test)

# Save states end to end on a live LC II (synthetic ROM, no assets): the
# re-save byte-identity AND the determinism property — same start, same
# cycle count, same snapshot — which is what detects state a visit()
# forgot. Also pins that a refused snapshot leaves the machine untouched.
add_executable(savestate_v8_test tests/savestate_v8_test.cpp)
target_link_libraries(savestate_v8_test PRIVATE pom68k_core)
add_test(NAME savestate_v8_test COMMAND savestate_v8_test)

# Save-state fan-out: the three 030 families (Sonora / VASP / RBV,
# incl. the IIci's AdbVia + Pic1654s + Rtc chunks) — re-save
# byte-identity + determinism across a restore, synthetic ROM.
add_executable(savestate_030_test tests/savestate_030_test.cpp)
target_link_libraries(savestate_030_test PRIVATE pom68k_core)
add_test(NAME savestate_030_test COMMAND savestate_030_test)

# Save-state fan-out: the four 040 families (Q605 / Centris / Q700 /
# Q630 — Dafb, Valkyrie, AscIosb, Ncr53c96 chunks), same properties.
add_executable(savestate_040_test tests/savestate_040_test.cpp)
target_link_libraries(savestate_040_test PRIVATE pom68k_core)
add_test(NAME savestate_040_test COMMAND savestate_040_test)

# Save-state fan-out: Mac II (NuBus/Toby/Cpu020) + compact 68000
# (Plus M0110 engine, SE ADB, Cpu68k), same properties.
add_executable(savestate_68k_test tests/savestate_68k_test.cpp)
target_link_libraries(savestate_68k_test PRIVATE pom68k_core)
add_test(NAME savestate_68k_test COMMAND savestate_68k_test
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# Keyboard through the real Cuda firmware (SRQ path — the 2026-07-23
# freeze repro). Soft-skips without assets.
add_executable(q605_cudalle_key_etalon tests/q605_cudalle_key_etalon.cpp)
target_link_libraries(q605_cudalle_key_etalon PRIVATE pom68k_core)
add_test(NAME q605_cudalle_key_etalon COMMAND q605_cudalle_key_etalon
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# M5 gate: real ROM boots a synthetic floppy through the full IWM/GCR
# chain and executes our boot-block code (soft-skips without a ROM).
add_executable(disk_boot_etalon tests/disk_boot_etalon.cpp)
target_link_libraries(disk_boot_etalon PRIVATE pom68k_core)
add_test(NAME disk_boot_etalon COMMAND disk_boot_etalon
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# M5 gate: boot a real System 6 floppy to the Finder (soft-skips
# without user-provided roms/macplus.rom + disks35/Disk605.dsk).
add_executable(system_boot_etalon tests/system_boot_etalon.cpp)
target_link_libraries(system_boot_etalon PRIVATE pom68k_core)
add_test(NAME system_boot_etalon COMMAND system_boot_etalon
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
# The Plus on an 800 K System 3.3 floppy (pinned disks35/ref/System 3.3.dsk,
# from the Infinite Mac clone, 2026-09-16): the "Plus/System on floppy"
# cell the backlog waited on, in drive A and — the ROM discovering it with
# drive A empty — in drive B.
add_test(NAME plus_system33_boot_etalon
         COMMAND system_boot_etalon "disks35/System 3.3.dsk"
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME plus_system33_external_boot_etalon
         COMMAND system_boot_etalon --external "disks35/System 3.3.dsk"
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(plus_system33_boot_etalon
                     plus_system33_external_boot_etalon PROPERTIES TIMEOUT 600)

# M7 gate: SCSI target device in isolation (soft-skips without image).
add_executable(scsi_disk_test tests/scsi_disk_test.cpp)
target_link_libraries(scsi_disk_test PRIVATE pom68k_core)
add_test(NAME scsi_disk_test COMMAND scsi_disk_test
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# The target's SCSI-2 surface: mode pages, the Apple page $30 signature
# and the formatter command set. Builds its own image — no asset, no skip.
add_executable(scsi_target_test tests/scsi_target_test.cpp)
target_link_libraries(scsi_target_test PRIVATE pom68k_core)
add_test(NAME scsi_target_test COMMAND scsi_target_test)

# M6 gate: the startup chime is a real decaying tone (soft-skips).
add_executable(sound_test tests/sound_test.cpp)
target_link_libraries(sound_test PRIVATE pom68k_core)
add_test(NAME sound_test COMMAND sound_test WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
include(${CMAKE_CURRENT_LIST_DIR}/Pom68kAudioGates.cmake)

# M7 gate: the NCR 5380 phase engine driven like the ROM's SCSI Manager.
add_executable(ncr5380_test tests/ncr5380_test.cpp)
target_link_libraries(ncr5380_test PRIVATE pom68k_core)
add_test(NAME ncr5380_test COMMAND ncr5380_test
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# Q6 gate: the NCR 53C96 command-driven phase engine driven like the
# Mac OS 8.1 SCSI Manager on the Quadra 605 (soft-skips without an image).
add_executable(ncr53c96_test tests/ncr53c96_test.cpp)
target_link_libraries(ncr53c96_test PRIVATE pom68k_core)
add_test(NAME ncr53c96_test COMMAND ncr53c96_test
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# M7 gate: full ROM boot from SCSI hard disk to the Finder (soft-skips).
add_executable(scsi_boot_etalon tests/scsi_boot_etalon.cpp)
target_link_libraries(scsi_boot_etalon PRIVATE pom68k_core)
add_test(NAME scsi_boot_etalon COMMAND scsi_boot_etalon
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(scsi_hfs_facade_test tests/scsi_hfs_facade_test.cpp)
target_link_libraries(scsi_hfs_facade_test PRIVATE pom68k_core)
add_test(NAME scsi_hfs_facade_test COMMAND scsi_hfs_facade_test
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# Gate: tools/dir2hfs.py fixture bake (MacBinary decode, data-only bare HFS
# volume, machfs round-trip). Without machfs it exits 77: ctest says Skipped,
# not Passed. The wrapper picks the interpreter at RUN time (a configure-time
# pick kept a pre-venv tree on the system python3, 2026-08-27).
add_test(NAME dir2hfs_selftest
         COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tools/run_dir2hfs_selftest.sh"
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
set_tests_properties(dir2hfs_selftest PROPERTIES SKIP_RETURN_CODE 77)

# The M0110A $79 keypad/arrow framing, byte for byte (no assets).
add_executable(m0110_keypad_test tests/m0110_keypad_test.cpp)
target_link_libraries(m0110_keypad_test PRIVATE pom68k_core)
add_test(NAME m0110_keypad_test COMMAND m0110_keypad_test)

# M5.5 gate: keyboard/mouse against the System 6 drivers (soft-skips).
add_executable(input_etalon tests/input_etalon.cpp)
target_link_libraries(input_etalon PRIVATE pom68k_core)
add_test(NAME input_etalon COMMAND input_etalon
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# O6.10 gate: SCC external/status interrupt for AppleTalk carrier
# sense (LC II open-line Break/Abort → LAP manager unblocks).
add_executable(scc_ext_test tests/scc_ext_test.cpp)
target_link_libraries(scc_ext_test PRIVATE pom68k_core)
add_test(NAME scc_ext_test COMMAND scc_ext_test)

include(${CMAKE_CURRENT_LIST_DIR}/Pom68kTimeGates.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/Pom68kLlapGates.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/Pom68kSerialGates.cmake)
# In-process AppleTalk stack gates (AtalkStack + AFP/PAP/MacIP services)
add_executable(atalk_stack_test tests/atalk_stack_test.cpp)
target_link_libraries(atalk_stack_test PRIVATE pom68k_core)
add_test(NAME atalk_stack_test COMMAND atalk_stack_test)
# The hub's live reconfiguration (the window's service form) and the
# --atalk-* relaunch family that carries it; links the app layer for that.
add_executable(atalk_hub_test tests/atalk_hub_test.cpp)
target_link_libraries(atalk_hub_test PRIVATE pom68k_app pom68k_core)
add_test(NAME atalk_hub_test COMMAND atalk_hub_test)
include(cmake/Pom68kCaptureGates.cmake)
# The three server-side network gates drive the host's POSIX socket API
# directly (unistd.h, arpa/inet.h) and the first MSVC compile of the test
# tree (release dispatch 34149915451, 2026-09-07) stopped on those includes.
# The product's own network code is portable; these harnesses are not yet,
# so Windows registers without them rather than not at all.
if(NOT WIN32)
add_executable(afp_server_test tests/afp_server_test.cpp)
target_link_libraries(afp_server_test PRIVATE pom68k_core)
add_test(NAME afp_server_test COMMAND afp_server_test)

add_executable(pap_server_test tests/pap_server_test.cpp)
target_link_libraries(pap_server_test PRIVATE pom68k_core)
add_test(NAME pap_server_test COMMAND pap_server_test)

add_executable(macip_gw_test tests/macip_gw_test.cpp)
target_link_libraries(macip_gw_test PRIVATE pom68k_core)
add_test(NAME macip_gw_test COMMAND macip_gw_test)
endif()
if(NOT WIN32 AND NOT EMSCRIPTEN)   # fake lp/lpstat scripts: /bin/sh + popen()
add_executable(print_queues_test tests/print_queues_test.cpp)
target_link_libraries(print_queues_test PRIVATE pom68k_core)
add_test(NAME print_queues_test COMMAND print_queues_test)
endif()

# DaynaPort SCSI/Link (Ethernet as a SCSI target) + the EtherLink bridge
# onto the same NAT the MacIP gateway uses.
# AppleTalk on the same card: AARP, extended RTMP and DDP over 802.3/SNAP.
add_executable(ethertalk_test tests/ethertalk_test.cpp)
target_include_directories(ethertalk_test PRIVATE tests)
target_link_libraries(ethertalk_test PRIVATE pom68k_core)
add_test(NAME ethertalk_test COMMAND ethertalk_test)

# Session files (src/SessionFile.h): the version-1 schema and its refusals,
# paths resolved against the file and kept relative below it (a moved
# directory reopens; spaces and UTF-8 survive), the precedence command line >
# session > environment through RuntimeConfig::parse, and MachineFactory's
# refusal of a ROM that starts another profile. No ROM, no image.
add_executable(session_config_test tests/session_config_test.cpp)
target_link_libraries(session_config_test PRIVATE pom68k_app pom68k_core)
add_test(NAME session_config_test COMMAND session_config_test)

add_executable(daynaport_test tests/daynaport_test.cpp)
target_include_directories(daynaport_test PRIVATE tests)
target_link_libraries(daynaport_test PRIVATE pom68k_app pom68k_core)
add_test(NAME daynaport_test COMMAND daynaport_test)

# Gate for the gate preamble: SHA-256 against FIPS 180-4 (padding
# boundaries included) and the drVolAtrb probe against both image
# layouts, synthesised in the test. Asset-free — it links nothing but
# the header, so it stays in `unit`.
add_executable(asset_fingerprint_test tests/asset_fingerprint_test.cpp)
add_test(NAME asset_fingerprint_test COMMAND asset_fingerprint_test)

# Reference media under ref/ are never opened for write-back: the first
# GUI session gets a persistent sibling under work/. No Apple asset needed.
add_executable(fixture_store_test tests/fixture_store_test.cpp)
target_include_directories(fixture_store_test PRIVATE
                           ${CMAKE_CURRENT_SOURCE_DIR}/src)
add_test(NAME fixture_store_test COMMAND fixture_store_test)

# assets.lock is useful in a clean clone too: validate its role-aware
# schema and every present user-provided file. In particular, a declared
# reference disk must live below hdv/ref/. Private runners add --strict to
# require the complete qualified set.
# `python3` explicitly: this script hashes files and needs no third-party
# module, so it has no business following the dir2hfs venv. It used to share
# that gate's ${POM68K_TOOLS_PYTHON} variable, and removing the variable when
# dir2hfs moved to a wrapper left this COMMAND starting with a non-executable
# .py path — "Process not started ... permission denied", caught the same
# minute by the tier run (2026-08-27).
add_test(NAME asset_lock_test
         COMMAND python3 tools/verify_assets.py
                 --manifest assets.lock --root .
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# The GUI ↔ machine-thread contract (src/MachineHost.h): queue ordering,
# the framebuffer double buffer, the engine-swap round trip, the pacing
# branches and the thread teardown. Before the GUI runtime split, this
# contract had six copies in the platform composition unit; it was lifted
# into a header on 2026-08-09. No ROM, no image.
# Host text typed into the guest (src/TextTyping.h): US/AZERTY planning
# and its refusals, machine-time scheduling independent of the poll rate,
# cancel, and on a real MachineHost the keys journaled as `key` events
# while the TypeText request is not. No ROM, no image.
add_executable(clipboard_typing_test tests/clipboard_typing_test.cpp)
target_link_libraries(clipboard_typing_test PRIVATE pom68k_core)
add_test(NAME clipboard_typing_test COMMAND clipboard_typing_test)

# The guest's TEXT scrap read from the host (src/GuestScrap.h): moved and
# purged handles, 24-bit master pointers, every refusal by name, bounds and
# the MacRoman table, on a flat image. No ROM, no image.
add_executable(guest_scrap_test tests/guest_scrap_test.cpp)
target_link_libraries(guest_scrap_test PRIVATE pom68k_core)
add_test(NAME guest_scrap_test COMMAND guest_scrap_test)

add_executable(machinehost_test tests/machinehost_test.cpp)
target_link_libraries(machinehost_test PRIVATE pom68k_core)
add_test(NAME machinehost_test COMMAND machinehost_test)

# The debugger service at that same boundary (src/DebugSession.h): a real
# machine thread per CPU family (000/020/030/040 synthetic rigs), stops
# before the instruction, one-instruction steps, Pause acknowledged at a
# quantum boundary, live breakpoint edits, effective engine, teardown and
# save-state isolation. Inspection side effects and MMU translation are
# gated by debug_inspection_test. No ROM, no image.
add_executable(debug_session_test tests/debug_session_test.cpp)
target_link_libraries(debug_session_test PRIVATE pom68k_core)
add_test(NAME debug_session_test COMMAND debug_session_test)
set_tests_properties(debug_session_test PROPERTIES TIMEOUT 120)
add_executable(debug_inspection_test tests/debug_inspection_test.cpp)
target_link_libraries(debug_inspection_test PRIVATE pom68k_core)
add_test(NAME debug_inspection_test COMMAND debug_inspection_test)

# The guest's SCSI bus view (src/GuestScsiView.h): the drive-queue and VCB
# walk on a synthetic low-memory image — refNum → SCSI ID, a mounted
# volume's name, and the bounds that keep a half-built System from being
# misread. No ROM, no image.
# The MFS reader (src/MfsVolume.h): a volume built in the test, then the
# pinned System 1.1 floppy when present (soft — the asset is private).
add_executable(mfs_volume_test tests/mfs_volume_test.cpp)
target_link_libraries(mfs_volume_test PRIVATE pom68k_core)
add_test(NAME mfs_volume_test COMMAND mfs_volume_test
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(guest_scsi_view_test tests/guest_scsi_view_test.cpp)
target_link_libraries(guest_scsi_view_test PRIVATE pom68k_core)
add_test(NAME guest_scsi_view_test COMMAND guest_scsi_view_test)

# The host ↔ guest-agent mailbox (src/ScsiAgentMailbox.h): the $C0 POLL /
# $C1 REPORT protocol, sequence matching and the heartbeat count. No ROM.
add_executable(scsi_agent_mailbox_test tests/scsi_agent_mailbox_test.cpp)
target_link_libraries(scsi_agent_mailbox_test PRIVATE pom68k_core)
add_test(NAME scsi_agent_mailbox_test COMMAND scsi_agent_mailbox_test)

# The cable coming out (docs/SCSI_HOTPLUG.md § 7): a fixed target detached
# between sessions is gone from both controllers' selection, a detach inside
# a session is refused and changes nothing, ScsiDisk::close() leaves a
# reusable slot, and detachScsi() on a 5380 board and a 53C96 board refuses
# the boot ID and the CD bay. Synthetic HFS image; no ROM, no asset.
add_executable(scsi_detach_test tests/scsi_detach_test.cpp)
target_link_libraries(scsi_detach_test PRIVATE pom68k_core)
add_test(NAME scsi_detach_test COMMAND scsi_detach_test)

# The relaunch line (DiskBays.h `relaunchExtras`): an interior gap in the
# positional extras list is carried as `emptybay` so the SCSI ids above it
# survive a relaunch; trailing gaps are dropped. Pure function, no ROM.
add_executable(relaunch_extras_test tests/relaunch_extras_test.cpp)
target_link_libraries(relaunch_extras_test PRIVATE pom68k_core)
add_test(NAME relaunch_extras_test COMMAND relaunch_extras_test)

# What the GUI's file browsers list (src/FolderListing.h): a dangling link
# does not end the listing, as macOS's /.VolumeIcon.icns did (issue #1).
add_executable(folder_listing_test tests/folder_listing_test.cpp)
target_link_libraries(folder_listing_test PRIVATE pom68k_app pom68k_core)
add_test(NAME folder_listing_test COMMAND folder_listing_test)

# Host-side HFS insertion (src/HfsInject.h, docs/SCSI_HOTPLUG.md § 8): on
# a blank volume, folders and files are added to the catalog B*-tree —
# leaf splits, an index level, a root split — and read back through the
# extents; the MDB counts, the bitmap and the leaf-key order are checked;
# the Startup Items installer is idempotent and refuses a volume without
# a blessed folder. MacBinary decoding on a synthetic file. No ROM.
add_executable(hfs_inject_test tests/hfs_inject_test.cpp)
target_link_libraries(hfs_inject_test PRIVATE pom68k_core)
add_test(NAME hfs_inject_test COMMAND hfs_inject_test)

# The shipped guest agent (share/README.md): share/POM68KDisques.bin is a
# MacBinary named POM68KDisques of type APPL with a resource fork; when the
# Retro68 build output exists it matches fork for fork (a stale copy
# fails); and the four packagings each carry the file. Reads the tree.
add_executable(agent_binary_test tests/agent_binary_test.cpp)
target_link_libraries(agent_binary_test PRIVATE pom68k_core)
add_test(NAME agent_binary_test COMMAND agent_binary_test
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# The input journal end to end (src/InputJournal.h + tests/InputReplay.h):
# format round-trip through a real file, then REPLAY DETERMINISM on a live
# synthetic-ROM LC II — restore one snapshot, replay one journal twice,
# byte-identical machines; replaying at all visibly changes the machine so
# the identity is not vacuous. The recording tap itself (applyCmds side,
# enum pairing, initial snapshot) is pinned in machinehost_test.
add_executable(input_journal_test tests/input_journal_test.cpp)
target_link_libraries(input_journal_test PRIVATE pom68k_core)
add_test(NAME input_journal_test COMMAND input_journal_test)

# The docs' citable invariants, checked against the code: compiled profile
# catalogue == what CLAUDE.md says, every gate CLAUDE.md names is registered,
# every registered gate carries a label, and the gate totals it quotes. Reads
# pom68k_gates.tsv, written at configure time by the tier block below.
add_executable(docs_test tests/docs_test.cpp)
target_include_directories(docs_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(docs_test PRIVATE pom68k_app)
target_compile_definitions(docs_test PRIVATE
    POM68K_GATE_ROSTER="${CMAKE_CURRENT_BINARY_DIR}/pom68k_gates.tsv"
    POM68K_GATE_ROSTER_ABSENT="${CMAKE_CURRENT_BINARY_DIR}/pom68k_gates_absent.tsv"
    POM68K_GATE_MANIFEST="${CMAKE_CURRENT_BINARY_DIR}/pom68k_gate_manifest.tsv"
    POM68K_PERF_BUDGET_FILE="${CMAKE_CURRENT_SOURCE_DIR}/performance_budgets.tsv"
    $<$<NOT:$<BOOL:${POM68K_JIT}>>:POM68K_NO_JIT> $<$<BOOL:${POM68K_JIT_NATIVE_BACKEND}>:POM68K_JIT_HAS_NATIVE>)
add_test(NAME docs_test COMMAND docs_test
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
# The abstraction catalogue (src/AbstractionCatalog.*) against the files it
# names, the firmware manifest, every platform kind, and the master table of
# docs/LLE_VS_HLE.md. Asset-free; runs from the source root.
add_executable(abstraction_catalog_test tests/abstraction_catalog_test.cpp)
target_link_libraries(abstraction_catalog_test PRIVATE pom68k_app)
add_test(NAME abstraction_catalog_test COMMAND abstraction_catalog_test
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# The env-knob surface against DEV.md § 5 and config_knobs.tsv. The exact
# registry classifies every name and checks product evidence against the
# configured gate roster. Links nothing; walks the source tree.
# The absent roster too: a product knob's evidence may be a host-conditional
# gate, and elsewhere that citation is not stale, only unregistered.
# POM68K_JIT_030_MEMBF cites the a64 alignment lockstep and turned this gate
# red on every x86-64 tree until this line existed (CHANGELOG 2026-08-28).
add_executable(config_test tests/config_test.cpp)
target_compile_definitions(config_test PRIVATE
    POM68K_GATE_ROSTER="${CMAKE_CURRENT_BINARY_DIR}/pom68k_gates.tsv"
    POM68K_GATE_ROSTER_ABSENT="${CMAKE_CURRENT_BINARY_DIR}/pom68k_gates_absent.tsv")
add_test(NAME config_test COMMAND config_test)

# The JIT store-inventory contract (TODO § B.4): a board claiming
# `kJitStoreInventoryComplete` gets its claim pinned at the source level —
# every ram_ store noted, no bulk copies, raw pointers only through the
# engine-guarded spans, the wrapper consulting the constant — and a board
# without the claim is held to its CACR flush. Walks the source tree like
# docs_test; links nothing.
add_executable(store_inventory_test tests/store_inventory_test.cpp)
add_test(NAME store_inventory_test COMMAND store_inventory_test)

# tests/PixelPin.h — the pixel-accurate screen pin the boot etalons carry
# (jalon 4). Gated here because the property that matters is the
# MECHANISM's: two screens with the same luminance ratio and different
# arrangements must pin differently, the masked menu-bar rows (where the
# clock lives) must not reach the pin, and a screen still changing must
# refuse to be pinned instead of recording a half-drawn frame. Reads
# tools/pixel_pins.tsv; links nothing.
add_executable(pixel_pin_test tests/pixel_pin_test.cpp)
add_test(NAME pixel_pin_test COMMAND pixel_pin_test
         WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})

# tests/FolderProbe.h — "did the guest create a folder?", the observable
# the three beyond-boot persist gates judge PASS/FAIL on. Gated here
# rather than through three six-minute machine runs, and because the
# thing it replaced was wrong twice over (case-sensitive, and reporting
# the most FREQUENT candidate instead of the one that moves).
add_executable(folderprobe_test tests/folderprobe_test.cpp)
add_test(NAME folderprobe_test COMMAND folderprobe_test)

# The peripheral LLE/HLE registry behind the "Périphériques" window. The
# window itself is compile-verified only (no gate opens an ImGui window),
# so everything that could be wrong lives below it and is gated here.
add_executable(peripheral_lle_test tests/peripheral_lle_test.cpp)
target_link_libraries(peripheral_lle_test PRIVATE pom68k_core)
add_test(NAME peripheral_lle_test COMMAND peripheral_lle_test)

# LLAP two-System etalon: two Mac II machines boot Sys 6 with AppleTalk
# seeded active on a shared virtual cable — real LAP address acquisition
# end-to-end (soft-skips without ROM+disk).
add_executable(llap_two_system_etalon tests/llap_two_system_etalon.cpp)
target_link_libraries(llap_two_system_etalon PRIVATE pom68k_core)
add_test(NAME llap_two_system_etalon COMMAND llap_two_system_etalon
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# M4.5 gate: SingleStepTests/680x0 68000 vectors (tests/fetch_sst_68000.sh; soft-skips
# when absent). SST gates: per-file agreement floors, tests/sst_floors/ (SstFloors.h).
add_executable(sst68000 tests/sst68000.cpp)
target_link_libraries(sst68000 PRIVATE moira)
set(POM68K_SST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/sst68000"
    CACHE PATH "Directory of SingleStepTests/680x0 68000 .json vectors")
add_test(NAME sst68000 COMMAND sst68000 "${POM68K_SST_DIR}"
         --known "${CMAKE_CURRENT_SOURCE_DIR}/tests/sst68000.known"
         --floors "${CMAKE_CURRENT_SOURCE_DIR}/tests/sst_floors/sst68000.tsv")

# Phase-2 gate (O4): oracle-agreed SST030 vectors against Moira M68030, generated
# locally by oracle/fuzz/fuzz030.py (oracle/README.md); soft-skips when absent.
add_executable(sst68030 tests/sst68030.cpp)
target_link_libraries(sst68030 PRIVATE moira)
set(POM68K_SST030_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/sst68030"
    CACHE PATH "Directory of oracle-generated SST030 .json vectors")
# --known: the rulings this July corpus holds (tests/sst68030.known); --strict-ram:
# a byte the core wrote and the oracle left alone fails too (the final list holds
# only changed bytes; tests/sst68030.cpp).
add_test(NAME sst68030 COMMAND sst68030 "${POM68K_SST030_DIR}"
         --known "${CMAKE_CURRENT_SOURCE_DIR}/tests/sst68030.known" --strict-ram
         --floors "${CMAKE_CURRENT_SOURCE_DIR}/tests/sst_floors/sst68030.tsv")

# Phase-3 gate (Q2): WinUAE-solo SST040 vectors against Moira M68LC040, generated
# locally by oracle/fuzz/fuzz040.py; soft-skips when absent.
add_executable(sst68040 tests/sst68040.cpp)
target_link_libraries(sst68040 PRIVATE moira)
set(POM68K_SST040_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/sst68040"
    CACHE PATH "Directory of oracle-generated SST040 .json vectors")
add_test(NAME sst68040 COMMAND sst68040 "${POM68K_SST040_DIR}"
         --known "${CMAKE_CURRENT_SOURCE_DIR}/tests/sst68040.known" --strict-ram
         --floors "${CMAKE_CURRENT_SOURCE_DIR}/tests/sst_floors/sst68040.tsv")

# O6.2 gates: LC II pseudo-VIA semantics + V8 memory controller.
# The six CPU wrappers that coverage measured at 0.00 % in the asset-free tier
# (2026-08-27): only the machine etalons ran them, so a clone with no private
# ROM compiled them and never executed one. A synthetic ROM and 160k cycles is
# not a conformance check -- the etalons stay that -- but it means a wrapper
# that stops constructing, resetting, fetching or advancing its clock fails on
# every host instead of only on one with assets.
add_executable(cpu_wrapper_smoke tests/cpu_wrapper_smoke.cpp)
target_link_libraries(cpu_wrapper_smoke PRIVATE pom68k_core)
add_test(NAME cpu_wrapper_smoke COMMAND cpu_wrapper_smoke)

add_executable(pseudovia_test tests/pseudovia_test.cpp)
target_link_libraries(pseudovia_test PRIVATE pom68k_core)
add_test(NAME pseudovia_test COMMAND pseudovia_test)

add_executable(v8_ramsize tests/v8_ramsize.cpp)
target_link_libraries(v8_ramsize PRIVATE pom68k_core)
add_test(NAME v8_ramsize COMMAND v8_ramsize)

# The Valkyrie's pixel clock, programmed by the Cuda over I2C (slave
# $28) — the last "bus not modelled" entry of LLE_VS_HLE.md § 1.1,
# closed 2026-08-02. Asserts through the frame cadence, not the setter.
# The floppy data-separator PLL (src/FluxPll.h, MAME fdc_pll_t) — the
# first step of the flux layer, LLE_VS_HLE.md § 1.3. Header-only, so it
# links against nothing but itself.
add_executable(flux_pll_test tests/flux_pll_test.cpp)
target_link_libraries(flux_pll_test PRIVATE pom68k_core)
add_test(NAME flux_pll_test COMMAND flux_pll_test)

add_executable(valkyrie_i2c_test tests/valkyrie_i2c_test.cpp)
target_link_libraries(valkyrie_i2c_test PRIVATE pom68k_core)
add_test(NAME valkyrie_i2c_test COMMAND valkyrie_i2c_test)

# MAME-parity gates (2026-08-05 audit, medium wave): free-running Valkyrie
# frame clock, SCC interrupt trio, 53C96 command queue, MSC SOUND_BUSY +
# PMU-driven CPU reset, EASC flavour, DAFB TurboSCSI hold-off.
add_executable(valkyrie_test tests/valkyrie_test.cpp)
target_link_libraries(valkyrie_test PRIVATE pom68k_core)
add_test(NAME valkyrie_test COMMAND valkyrie_test)

add_executable(scc_int_test tests/scc_int_test.cpp)
target_link_libraries(scc_int_test PRIVATE pom68k_core)
add_test(NAME scc_int_test COMMAND scc_int_test)

# MAME-parity gate (low wave): T2 PB6 pulse counting, SR recirculation,
# T1-driven PB7 square wave.
add_executable(via6522_parity_test tests/via6522_parity_test.cpp)
target_link_libraries(via6522_parity_test PRIVATE pom68k_core)
add_test(NAME via6522_parity_test COMMAND via6522_parity_test)

# The RTC battery file on the four platforms that gained it 2026-08-06
# (compacts, Mac II family, IIfx; the Duo's is in msc_parity_test).
add_executable(rtc_pram_test tests/rtc_pram_test.cpp)
target_link_libraries(rtc_pram_test PRIVATE pom68k_core)
add_test(NAME rtc_pram_test COMMAND rtc_pram_test)

add_executable(ncr53c96_queue_test tests/ncr53c96_queue_test.cpp)
target_link_libraries(ncr53c96_queue_test PRIVATE pom68k_core)
add_test(NAME ncr53c96_queue_test COMMAND ncr53c96_queue_test
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(msc_parity_test tests/msc_parity_test.cpp)
target_link_libraries(msc_parity_test PRIVATE pom68k_core)
add_test(NAME msc_parity_test COMMAND msc_parity_test)

add_executable(asc_easc_test tests/asc_easc_test.cpp)
target_link_libraries(asc_easc_test PRIVATE pom68k_core)
add_test(NAME asc_easc_test COMMAND asc_easc_test)

add_executable(q700_turboscsi_test tests/q700_turboscsi_test.cpp)
target_link_libraries(q700_turboscsi_test PRIVATE pom68k_core)
add_test(NAME q700_turboscsi_test COMMAND q700_turboscsi_test
         WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

# O6.6 gate: ASC-V8 FIFO/level-IRQ semantics (boot beep depends on it).
add_executable(asc_test tests/asc_test.cpp)
target_link_libraries(asc_test PRIVATE pom68k_core)
add_test(NAME asc_test COMMAND asc_test)

# Q8 gate: PrimeTime/IOSB $BB ASC stereo FIFOs + level IRQ semantics.
add_executable(q605_asc_test tests/q605_asc_test.cpp)
target_link_libraries(q605_asc_test PRIVATE pom68k_core)
add_test(NAME q605_asc_test COMMAND q605_asc_test)

# ASC stays per-tick: its seven-gate deadline experiment measured slower.
