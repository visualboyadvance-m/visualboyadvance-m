# This defines the `vbam-core-fake` library, which is used for providing a fake
# implementation of the core library for testing purposes.

if(NOT BUILD_TESTING)
    return()
endif()

add_library(vbam-core-fake OBJECT)

target_sources(vbam-core-fake
    PRIVATE
    fake_core.cpp
)

# save_state_tests: hardening regression tests for the save state
# deserializers. Each case hands a hand-crafted blob to a *ReadGame()
# function, which is what loading a malicious .sgm does, and asserts the
# values that reach the emulator globals are in range. No ROMs needed, so
# unlike the accuracy suites these always run.
if(NOT COMPILE_ONLY)
    add_executable(save_state_tests
        save_state_test_env.cpp
        gb_cheats_save_state_test.cpp
        gb_bank_save_state_test.cpp
        gba_flash_save_state_test.cpp
        gba_eeprom_save_state_test.cpp
        gba_sound_save_state_test.cpp
    )
    target_link_libraries(save_state_tests PRIVATE
        vbam-core
        vbam-core-fake
        GTest::gtest_main
    )
    target_compile_definitions(save_state_tests PRIVATE
        VBAM_TEST_TMP_DIR="${CMAKE_CURRENT_BINARY_DIR}"
    )
    if(APPLE)
        if(NOT LIBICONV_LIB)
            find_library(LIBICONV_LIB NAMES libiconv iconv)
        endif()
        target_link_libraries(save_state_tests PRIVATE
            "-framework CoreFoundation" ${LIBICONV_LIB})
    endif()

    if(NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
        vbam_gtest_discover_tests(save_state_tests)
    endif()
endif()

# gba_bios_tests: the built-in BIOS's calls, against what the GBA's does.
if(NOT COMPILE_ONLY AND NOT VBAM_TARGET_RETRO68)
    add_executable(gba_bios_tests gba_bios_test.cpp)
    target_link_libraries(gba_bios_tests PRIVATE
        vbam-core
        vbam-core-fake
        GTest::gtest_main
    )
    if(APPLE)
        if(NOT LIBICONV_LIB)
            find_library(LIBICONV_LIB NAMES libiconv iconv)
        endif()
        target_link_libraries(gba_bios_tests PRIVATE
            "-framework CoreFoundation" ${LIBICONV_LIB})
    endif()

    if(NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
        vbam_gtest_discover_tests(gba_bios_tests)
    endif()
endif()

# link_upnp_tests: the link's UPnP module without a router -- address
# classification, the loopback/option checks, the stub without ENABLE_UPNP.
# Nothing in it reaches the network.
if(ENABLE_LINK AND NOT COMPILE_ONLY)
    add_executable(link_upnp_tests link_upnp_test.cpp)
    target_link_libraries(link_upnp_tests PRIVATE
        vbam-core
        vbam-core-fake
        GTest::gtest_main
    )
    if(APPLE)
        if(NOT LIBICONV_LIB)
            find_library(LIBICONV_LIB NAMES libiconv iconv)
        endif()
        target_link_libraries(link_upnp_tests PRIVATE
            "-framework CoreFoundation" ${LIBICONV_LIB})
    endif()

    if(NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
        vbam_gtest_discover_tests(link_upnp_tests)
    endif()
endif()

# link_stream_tests: the network link's stream and its datagrams, two ends
# over a loopback connection that a proxy delays; link_rollback_tests: the
# rollback link's protocol, two consoles with a game that cannot be guessed;
# gb_four_player_tests: the Game Boy's Four Player Adapter by itself;
# link_joybus_tests: the JOY bus link, with a stand-in for Dolphin.
if(ENABLE_LINK AND NOT COMPILE_ONLY AND NOT VBAM_TARGET_RETRO68)
    foreach(_test link_stream link_rollback gb_four_player link_joybus)
        add_executable(${_test}_tests ${_test}_test.cpp)
        target_link_libraries(${_test}_tests PRIVATE
            vbam-core
            vbam-core-fake
            GTest::gtest_main
        )
        # The stream's header is the core's own, with the bundled SFML's.
        target_include_directories(${_test}_tests PRIVATE
            ${CMAKE_SOURCE_DIR}/third_party/sfml/include
            ${CMAKE_SOURCE_DIR}/third_party/sfml/include/SFML/Network
            ${CMAKE_SOURCE_DIR}/third_party/sfml/include/SFML/System
            ${CMAKE_SOURCE_DIR}/third_party/include/nonstd
            ${CMAKE_SOURCE_DIR}/third_party/include/ghc)
        target_compile_definitions(${_test}_tests PRIVATE SFML_STATIC)
        target_link_libraries(${_test}_tests PRIVATE Threads::Threads)
        if(WIN32)
            target_link_libraries(${_test}_tests PRIVATE ws2_32)
        endif()
        if(APPLE)
            if(NOT LIBICONV_LIB)
                find_library(LIBICONV_LIB NAMES libiconv iconv)
            endif()
            target_link_libraries(${_test}_tests PRIVATE
                "-framework CoreFoundation" ${LIBICONV_LIB})
        endif()

        if(NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
            vbam_gtest_discover_tests(${_test}_tests)
        endif()
    endforeach()
endif()

# And with whatever malloc() gives filled with rubbish, as a heap in use has
# it (glibc only): the two consoles must start out the same all the same.
if(TARGET link_rollback_tests AND (NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR))
    add_test(NAME link.rollback.dirty_heap
        COMMAND link_rollback_tests --gtest_filter=*/0)
    set_tests_properties(link.rollback.dirty_heap PROPERTIES
        ENVIRONMENT "GLIBC_TUNABLES=glibc.malloc.perturb=85"
        LABELS "link" TIMEOUT 600)
endif()

# link_guess_tests: how the rollback link's guesses (linkGuess.h) do on the
# recorded sessions.
if(NOT COMPILE_ONLY AND NOT VBAM_TARGET_RETRO68)
    add_executable(link_guess_tests link_guess_test.cpp)
    target_link_libraries(link_guess_tests PRIVATE GTest::gtest_main ZLIB::ZLIB)
    target_include_directories(link_guess_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
    target_compile_definitions(link_guess_tests PRIVATE
        LINK_TRACES="${CMAKE_CURRENT_SOURCE_DIR}/")

    if(NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
        vbam_gtest_discover_tests(link_guess_tests)
    endif()
endif()

# link_playout_tests: button press mode's playout buffer and its sound,
# which need nothing of the core.
if(NOT COMPILE_ONLY AND NOT VBAM_TARGET_RETRO68)
    add_executable(link_playout_tests link_playout_test.cpp)
    target_link_libraries(link_playout_tests PRIVATE GTest::gtest_main)
    target_include_directories(link_playout_tests PRIVATE ${CMAKE_SOURCE_DIR}/src)
    if(NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
        vbam_gtest_discover_tests(link_playout_tests)
    endif()
endif()

# suite_runner: headless driver for mGBA's suite.gba accuracy tests.
add_executable(suite_runner suite_runner.cpp)
target_link_libraries(suite_runner PRIVATE vbam-core ghc-filesystem)

# pc_semantics_test: ARM7TDMI PC-write semantics (bit-1 retention on
# ARM-state PC writes, BX state select, Thumb PC writes) plus the
# Emerald box-name ACE equivalence check. Needs no ROM; always registered.
add_executable(pc_semantics_test pc_semantics_test.cpp)
target_link_libraries(pc_semantics_test PRIVATE vbam-core)
if(NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
    # A session over the rollback link (doc/link-rollback.md): <name> as fast
    # as it is played otherwise, <name>.latency at real time 40 ms each way,
    # which must average 55 frames a second, and <name>.check going back 2
    # frames every 2 on top of the link's own going back
    # (VBAM_ROLLBACK_CHECK, linkRollback.cpp), which must leave the game
    # exactly where it was.
    function(vbam_link_rollback_tests name label)
        foreach(_variant "" .latency .check)
            set(_pace --speed 3)
            if(_variant STREQUAL ".latency")
                set(_pace --speed 1 --latency-ms 40 --min-avg-fps 55)
            endif()
            set(_dump "${CMAKE_CURRENT_BINARY_DIR}/${name}${_variant}")
            file(MAKE_DIRECTORY "${_dump}")
            add_test(NAME ${name}${_variant}
                     COMMAND ${ARGN} --mode rollback --dump "${_dump}"
                         ${_pace} --timeout 2000)
        endforeach()
        set_tests_properties(${name}.check PROPERTIES
            ENVIRONMENT "VBAM_ROLLBACK_CHECK=2")
        set_tests_properties(${name} ${name}.latency ${name}.check PROPERTIES
            LABELS "link;${label};rollback" TIMEOUT 900)
    endfunction()

    # MinGW: through the wrapper vbam_gtest_discover_tests() uses, which puts
    # the toolchain's bin directory first on PATH. Otherwise the runtime DLLs
    # (libwinpthread-1.dll) come from whatever is first on PATH -- another
    # architecture's on CI -- and the loader's error dialog holds the test
    # until it times out.
    set(_pc_semantics_test pc_semantics_test)
    if(MINGW AND MINGW_TEST_WRAPPER)
        set(_pc_semantics_test "${MINGW_TEST_WRAPPER}" $<TARGET_FILE:pc_semantics_test>)
    endif()
    add_test(NAME pc_semantics COMMAND ${_pc_semantics_test})
    set_tests_properties(pc_semantics PROPERTIES TIMEOUT 60)
endif()

# video_capture_test: DMA3 video-capture mode (start timing 3). Builds its
# own ROM in memory; always registered.
add_executable(video_capture_test video_capture_test.cpp)
target_link_libraries(video_capture_test PRIVATE vbam-core)
if(NOT CMAKE_CROSSCOMPILING OR CMAKE_CROSSCOMPILING_EMULATOR)
    set(_video_capture_test video_capture_test)
    if(MINGW AND MINGW_TEST_WRAPPER)
        set(_video_capture_test "${MINGW_TEST_WRAPPER}" $<TARGET_FILE:video_capture_test>)
    endif()
    add_test(NAME gba.dma.video_capture COMMAND ${_video_capture_test})
    set_tests_properties(gba.dma.video_capture PROPERTIES TIMEOUT 60)
endif()
if(APPLE)
    # Link iconv by its resolved path (the SDK .tbd) rather than a bare
    # `-liconv`. Non-Apple toolchains (e.g. a Nix/Homebrew Clang) do not
    # implicitly search the macOS SDK's usr/lib for `-l` flags.
    if(NOT LIBICONV_LIB)
        find_library(LIBICONV_LIB NAMES libiconv iconv)
    endif()
    target_link_libraries(suite_runner PRIVATE
        "-framework CoreFoundation" ${LIBICONV_LIB})
endif()

# frame_dump: headless frame dumper (GBA and Game Boy), for chasing rendering
# artifacts. Runs a ROM with no GUI and writes the visible frames as raw RGBA
# and/or PNGs, so the pixels a renderer would be handed can be diffed against
# a screen capture or bisected by frame.
#
# Its --state-check K saves a state, runs K frames, loads the state and runs
# them again, and fails unless the replay gives the same pictures and the
# same states, frame by frame: a loaded state must run as the game played
# straight through does, which a link that rolls back to correct a guess
# depends on. gba.savestate.replay runs it on the vendored suite.gba with
# pressed keys, gb.savestate.replay.* on vendored mooneye ROMs that exercise
# the PPU, timer, OAM DMA and serial timing, loading a state every frame.
# The states are the raw snapshots the rollback link takes.
#
# --rollback-check K does the same through the rollback link's history
# (core/base/rollback.h): back K frames every K frames, the frames run again
# with their recorded buttons and clocks while the host answers others, and
# nothing may be drawn or played (gba.rollback.replay, gb.rollback.replay).
add_executable(frame_dump frame_dump.cpp)
target_link_libraries(frame_dump PRIVATE vbam-core vbam-components-filters-agb)
if(APPLE)
    if(NOT LIBICONV_LIB)
        find_library(LIBICONV_LIB NAMES libiconv iconv)
    endif()
    target_link_libraries(frame_dump PRIVATE
        "-framework CoreFoundation" ${LIBICONV_LIB})
endif()
set(_frame_dump frame_dump)
if(MINGW AND MINGW_TEST_WRAPPER)
    set(_frame_dump "${MINGW_TEST_WRAPPER}" $<TARGET_FILE:frame_dump>)
endif()
add_test(NAME gba.savestate.replay
         COMMAND ${_frame_dump} "${CMAKE_CURRENT_SOURCE_DIR}/suite.gba"
             --skip 0 --frames 300 --state-check 3 --input-seed 3 --out -)
# 300 frames: a Debug build on the CI's Macs runs the suite with a state
# every 3 frames at about 3 frames a second.
set_tests_properties(gba.savestate.replay PROPERTIES
    LABELS "savestate" TIMEOUT 600)
add_test(NAME gba.rollback.replay
         COMMAND ${_frame_dump} "${CMAKE_CURRENT_SOURCE_DIR}/suite.gba"
             --skip 0 --frames 300 --rollback-check 4 --input-seed 3 --out -)
set_tests_properties(gba.rollback.replay PROPERTIES
    LABELS "savestate" TIMEOUT 600)
add_test(NAME gb.rollback.replay
         COMMAND ${_frame_dump}
             "${CMAKE_CURRENT_SOURCE_DIR}/mooneye/acceptance/ppu/intr_2_mode0_timing_sprites.gb"
             --skip 0 --frames 300 --rollback-check 2 --out -)
set_tests_properties(gb.rollback.replay PROPERTIES
    LABELS "savestate" TIMEOUT 300)
foreach(_rom ppu/intr_2_mode0_timing_sprites ppu/lcdon_timing-GS
        ppu/stat_irq_blocking timer/tima_reload timer/rapid_toggle
        oam_dma/sources-GS serial/boot_sclk_align-dmgABCmgb)
    string(REGEX REPLACE "^.*/" "" _name "${_rom}")
    add_test(NAME gb.savestate.replay.${_name}
             COMMAND ${_frame_dump}
                 "${CMAKE_CURRENT_SOURCE_DIR}/mooneye/acceptance/${_rom}.gb"
                 --skip 0 --frames 300 --state-check 1 --out -)
    set_tests_properties(gb.savestate.replay.${_name} PROPERTIES
        LABELS "savestate" TIMEOUT 300)
endforeach()

# audio_dump: frame_dump's counterpart for sound. Runs a ROM with no GUI and
# writes the sound the core gives its sound driver to a WAV file, with its
# levels and a hash, and compares it with one written before (--compare),
# for listening to the cores' sound or comparing two builds'.
# gba.audio.dump and gb.audio.dump check that every frame gives its samples.
add_executable(audio_dump audio_dump.cpp)
target_link_libraries(audio_dump PRIVATE vbam-core)
if(APPLE)
    if(NOT LIBICONV_LIB)
        find_library(LIBICONV_LIB NAMES libiconv iconv)
    endif()
    target_link_libraries(audio_dump PRIVATE
        "-framework CoreFoundation" ${LIBICONV_LIB})
endif()
set(_audio_dump audio_dump)
if(MINGW AND MINGW_TEST_WRAPPER)
    set(_audio_dump "${MINGW_TEST_WRAPPER}" $<TARGET_FILE:audio_dump>)
endif()
add_test(NAME gba.audio.dump
         COMMAND ${_audio_dump} "${CMAKE_CURRENT_SOURCE_DIR}/suite.gba"
             --frames 120 --input-seed 3 --out - --expect-samples)
add_test(NAME gb.audio.dump
         COMMAND ${_audio_dump}
             "${CMAKE_CURRENT_SOURCE_DIR}/mooneye/acceptance/timer/tima_reload.gb"
             --frames 120 --rate 48000 --out - --expect-samples)
set_tests_properties(gba.audio.dump gb.audio.dump PROPERTIES TIMEOUT 120)

# emulator_threads_test: two GBA and two Game Boy emulators run one after the
# other, then all at once in threads of their own; every frame's picture and
# the final states must match, so nothing an emulator uses is shared.
# A target with no threads (DOS, where the port is single-threaded and must
# not link Pth) has no such test.
find_package(Threads QUIET)
if(Threads_FOUND)
    add_executable(emulator_threads_test emulator_threads_test.cpp)
    target_link_libraries(emulator_threads_test PRIVATE vbam-core Threads::Threads)
    set(_emulator_threads_test emulator_threads_test)
    if(MINGW AND MINGW_TEST_WRAPPER)
        set(_emulator_threads_test "${MINGW_TEST_WRAPPER}" $<TARGET_FILE:emulator_threads_test>)
    endif()
    add_test(NAME emulator.threads
             COMMAND ${_emulator_threads_test} "${CMAKE_CURRENT_SOURCE_DIR}/suite.gba"
                 "${CMAKE_CURRENT_SOURCE_DIR}/mooneye/acceptance/ppu/stat_irq_blocking.gb"
                 "${CMAKE_CURRENT_SOURCE_DIR}/mooneye/acceptance/timer/tima_reload.gb"
                 --frames 120)
    set_tests_properties(emulator.threads PROPERTIES TIMEOUT 600)
endif()

# gb_suite_runner: headless driver for Blargg's Game Boy / Game Boy Color
# test ROMs. Captures pass/fail via the GB serial port (SB/SC).
add_executable(gb_suite_runner gb_suite_runner.cpp)
target_link_libraries(gb_suite_runner PRIVATE vbam-core ghc-filesystem)
if(ENABLE_LINK)
    # Across hosts (link_remote.h): the latency proxy's thread and the
    # barrier's socket.
    target_link_libraries(gb_suite_runner PRIVATE Threads::Threads)
    if(WIN32 AND NOT MINGW)
        target_link_libraries(gb_suite_runner PRIVATE ws2_32)
    endif()
endif()

# stb_image.h's tRNS handler writes img_n bytes into a tc[3], which the guard
# two lines above it -- `if (!(s->img_n & 1)) return`, leaving img_n 1 or 3 --
# makes safe, and which is more than GCC tracks. gb_suite_runner.cpp already
# turns the warning off around the include, and that silences the compile; with
# LTO the check runs a second time at link, over a constprop clone of
# stbi__parse_png_file that the pragma's region no longer covers, so the flag
# has to be on the link as well.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_options(gb_suite_runner PRIVATE -Wno-stringop-overflow)
endif()
if(APPLE)
    if(NOT LIBICONV_LIB)
        find_library(LIBICONV_LIB NAMES libiconv iconv)
    endif()
    target_link_libraries(gb_suite_runner PRIVATE
        "-framework CoreFoundation" ${LIBICONV_LIB})
endif()

# link_ipc_test / link_socket_runner: two-process harnesses for the local
# IPC link (shared memory + named semaphores + flock liveness) and the LAN
# TCP link. They drive both endpoints at the gbaLink API level, so no ROMs
# are needed; each scenario is its own ctest entry. All three run on
# Windows too, where the second process is the test run again rather than
# a fork() (link_test_support.h; emerald_link_runner carries its own
# Windows spawn since it defines its own system-callback stubs).
if(ENABLE_LINK AND (UNIX OR WIN32) AND NOT ANDROID AND NOT CMAKE_CROSSCOMPILING)
    # emerald_link_runner is a two-process debugging harness that drives a
    # real commercial ROM (Pokémon Emerald) through a link session with
    # scripted input and PNG frame dumps. The target always builds here;
    # ctest registration is gated on the TEST_EMERALD_* cache vars
    # further down since the ROM cannot be bundled; without it the tests
    # replay recordings of the sessions. The battery save, the input scripts
    # and the recordings are vendored (emerald-fixtures.md).
    find_package(Threads REQUIRED) # the latency proxy's thread
    set(_link_runners link_ipc_test link_socket_runner link_rfu_runner
        link_buttons_runner emerald_link_runner)
    foreach(_link_runner ${_link_runners})
        add_executable(${_link_runner} ${_link_runner}.cpp)
        target_link_libraries(${_link_runner} PRIVATE vbam-core Threads::Threads)
        if(APPLE)
            if(NOT LIBICONV_LIB)
                find_library(LIBICONV_LIB NAMES libiconv iconv)
            endif()
            target_link_libraries(${_link_runner} PRIVATE
                "-framework CoreFoundation" ${LIBICONV_LIB})
        endif()
    endforeach()

    # MinGW: through the wrapper vbam_gtest_discover_tests() uses, which puts
    # the toolchain's bin directory first on PATH. Otherwise the runtime DLLs
    # (libwinpthread-1.dll) come from whatever is first on PATH -- another
    # architecture's on CI -- and the loader's error dialog holds the test
    # until it times out. The child the test starts inherits the PATH.
    set(_link_ipc_test link_ipc_test)
    if(MINGW AND MINGW_TEST_WRAPPER)
        set(_link_ipc_test "${MINGW_TEST_WRAPPER}" $<TARGET_FILE:link_ipc_test>)
    endif()
    foreach(_t role_assignment stale_recovery gb_exchange gb_third_instance
            idle_overflow multiboot)
        add_test(NAME link.ipc.${_t} COMMAND ${_link_ipc_test} --test ${_t})
        set_tests_properties(link.ipc.${_t} PROPERTIES
            LABELS "link" TIMEOUT 120)
    endforeach()
    # The 2-player GBA cable exchange is the most timing-coupled scenario;
    # it gets its own name so the deterministic tests above stay the gate
    # if it ever needs to be excluded on a loaded CI runner.
    add_test(NAME link.ipc.cable COMMAND ${_link_ipc_test} --test gba_cable_2p)
    set_tests_properties(link.ipc.cable PROPERTIES
        LABELS "link" TIMEOUT 120)
    # General-Purpose (RCNT GPIO) pin exchange over the IPC cable.
    add_test(NAME link.ipc.gp COMMAND ${_link_ipc_test} --test gp_exchange)
    set_tests_properties(link.ipc.gp PROPERTIES
        LABELS "link" TIMEOUT 120)

    # link_socket_runner's bind_conflict test opens a plain winsock
    # listener of its own, ahead of anything the SFML layer starts; name
    # ws2_32 rather than counting on it arriving through the static
    # SFML network library. MinGW adds it toolchain-wide already.
    if(WIN32 AND NOT MINGW)
        target_link_libraries(link_socket_runner PRIVATE ws2_32)
    endif()

    # Button press mode's two to four players, each at the console's speed,
    # with a game of the test's own (link_buttons_runner).
    set(_link_buttons_test link_buttons_runner)
    if(MINGW AND MINGW_TEST_WRAPPER)
        set(_link_buttons_test "${MINGW_TEST_WRAPPER}" $<TARGET_FILE:link_buttons_runner>)
    endif()
    if(WIN32 AND NOT MINGW)
        target_link_libraries(link_buttons_runner PRIVATE ws2_32)
    endif()
    foreach(_n 2 3 4)
        add_test(NAME link.buttons.players${_n}
            COMMAND ${_link_buttons_test} --players ${_n})
        set_tests_properties(link.buttons.players${_n} PROPERTIES
            LABELS "link" TIMEOUT 150)
    endforeach()
    # The throttle and the speed-up button while linked.
    add_test(NAME link.speed COMMAND ${_link_buttons_test} --speed)
    set_tests_properties(link.speed PROPERTIES LABELS "link" TIMEOUT 60)

    set(_link_socket_test link_socket_runner)
    if(MINGW AND MINGW_TEST_WRAPPER)
        set(_link_socket_test "${MINGW_TEST_WRAPPER}" $<TARGET_FILE:link_socket_runner>)
    endif()
    foreach(_t handshake handshake_retry cable slave_commit pause
            idle_overflow gb gb_late gb_collide disconnect
            disconnect_goodbye reconnect bind_conflict gp banner seats multiboot)
        add_test(NAME link.socket.${_t}
            COMMAND ${_link_socket_test} --test ${_t})
        set_tests_properties(link.socket.${_t} PROPERTIES
            LABELS "link" TIMEOUT 120)
    endforeach()
    # The same over an Internet path: 100 ms each way (a 200 ms round trip,
    # across an ocean), through link_latency_proxy.h's fixed-delay proxy;
    # over a typical one (VBAM_LINK_TEST_NET_INTERNET: a slower upload,
    # jitter, a retransmission's stall every few seconds, a 4 Mbit/s line,
    # messages split across reads and merged into one); and over a rough
    # one (VBAM_LINK_TEST_NET_ROUGH: worse on every count).
    set(VBAM_LINK_TEST_NET_INTERNET
        "up=60,down=30,jitter=25,stall=300/3000,rate=4000,frag,merge")
    set(VBAM_LINK_TEST_NET_ROUGH
        "up=150,down=60,jitter=60,stall=1000/2000,rate=2000,frag,seed=9")
    foreach(_t handshake handshake_retry cable slave_commit pause
            idle_overflow gb disconnect disconnect_goodbye reconnect gp)
        add_test(NAME link.socket.latency.${_t}
            COMMAND ${_link_socket_test} --test ${_t} --latency-ms 100)
        add_test(NAME link.socket.internet.${_t}
            COMMAND ${_link_socket_test} --test ${_t}
                --net ${VBAM_LINK_TEST_NET_INTERNET})
        add_test(NAME link.socket.rough.${_t}
            COMMAND ${_link_socket_test} --test ${_t}
                --net ${VBAM_LINK_TEST_NET_ROUGH})
        set_tests_properties(link.socket.latency.${_t}
            link.socket.internet.${_t} link.socket.rough.${_t} PROPERTIES
            LABELS "link" TIMEOUT 120)
    endforeach()
    # The rough path's, the broken path's and the resume tests below print
    # the link's trace, which ctest shows when one fails: they have failed
    # on loaded CI machines in ways nothing else reproduced.
    foreach(_t handshake handshake_retry cable slave_commit pause
            idle_overflow gb disconnect disconnect_goodbye reconnect gp)
        set_tests_properties(link.socket.rough.${_t} PROPERTIES
            ENVIRONMENT "VBAM_TRACE_CABLE=1")
    endforeach()
    # A path that breaks mid-session, without the link holding the
    # emulation, and the link must close promptly afterwards: one gone
    # silent (a peer that vanished) must end the session on both sides; one
    # reset, or forgotten by a router while both sides were quiet, is
    # resumed, and the session must go on.
    set(_link_breaks "cut=1500" "blackhole=1500" "idle=800")
    foreach(_b ${_link_breaks})
        string(REGEX REPLACE "=.*" "" _bn "${_b}")
        foreach(_t cable gb)
            add_test(NAME link.socket.path_break.${_t}.${_bn}
                COMMAND ${_link_socket_test} --test path_break_${_t}
                    --net delay=20,${_b})
            set_tests_properties(link.socket.path_break.${_t}.${_bn} PROPERTIES
                LABELS "link" TIMEOUT 120
                ENVIRONMENT "VBAM_TRACE_CABLE=1")
        endforeach()
    endforeach()

    # A path reset again and again: the session is resumed each time, and
    # nothing sent is lost or repeated (resume_cable, resume_gb).
    set(_resume_rounds_cable 400)
    set(_resume_rounds_gb 150)
    foreach(_t cable gb)
        add_test(NAME link.socket.resume.${_t}
            COMMAND ${_link_socket_test} --test resume_${_t}
                --rounds ${_resume_rounds_${_t}}
                --net delay=20,cut=1500)
        add_test(NAME link.socket.resume.${_t}.internet
            COMMAND ${_link_socket_test} --test resume_${_t} --rounds 120
                --net ${VBAM_LINK_TEST_NET_INTERNET},cut=2500)
        # Every second connection breaks before the player's hello is in:
        # that one is no reason to give the session up either.
        add_test(NAME link.socket.resume.${_t}.recut
            COMMAND ${_link_socket_test} --test resume_${_t}
                --net delay=20,cut=1500,recut=30)
        # Or at once, before the player has seen it connect.
        add_test(NAME link.socket.resume.${_t}.recut_early
            COMMAND ${_link_socket_test} --test resume_${_t} --rounds 100
                --net delay=20,cut=1000,recut=1)
        set_tests_properties(link.socket.resume.${_t}
            link.socket.resume.${_t}.recut
            link.socket.resume.${_t}.recut_early
            link.socket.resume.${_t}.internet PROPERTIES
            LABELS "link" TIMEOUT 360)
        set_tests_properties(link.socket.resume.${_t}
            link.socket.resume.${_t}.recut
            link.socket.resume.${_t}.recut_early
            link.socket.resume.${_t}.internet PROPERTIES
            ENVIRONMENT "VBAM_TRACE_CABLE=1")
    endforeach()

    # Bytes and packets among the link's that are none of it: passed over,
    # and the session goes on (VBAM_LINK_TEST_JUNK, gbaLinkStream.cpp).
    foreach(_t cable gb gp pause)
        add_test(NAME link.socket.junk.${_t}
            COMMAND ${_link_socket_test} --test ${_t})
        set_tests_properties(link.socket.junk.${_t} PROPERTIES
            LABELS "link" TIMEOUT 120
            ENVIRONMENT "VBAM_LINK_TEST_JUNK=2;VBAM_TRACE_CABLE=1")
    endforeach()

    # The Wireless Adapter without a ROM (link_rfu_runner): a parent and a
    # child that speak the adapter's protocol as a game's RFU library does
    # meet in a room and swap numbered packets every frame, and every
    # packet must cross once and in order, over IPC and sockets, over an
    # Internet's latency, and over one side stopping for 1.5 s.
    set(_link_rfu_test link_rfu_runner)
    if(MINGW AND MINGW_TEST_WRAPPER)
        set(_link_rfu_test "${MINGW_TEST_WRAPPER}" $<TARGET_FILE:link_rfu_runner>)
    endif()
    if(WIN32 AND NOT MINGW)
        target_link_libraries(link_rfu_runner PRIVATE ws2_32)
    endif()
    foreach(_m ipc socket)
        add_test(NAME link.rfu.${_m}
            COMMAND ${_link_rfu_test} --mode ${_m})
        if(_m STREQUAL "socket")
            add_test(NAME link.rfu.socket.junk
                COMMAND ${_link_rfu_test} --mode socket)
            set_tests_properties(link.rfu.socket.junk PROPERTIES
                LABELS "link" TIMEOUT 120 ENVIRONMENT "VBAM_LINK_TEST_JUNK=3")
        endif()
        add_test(NAME link.rfu.${_m}.pause
            COMMAND ${_link_rfu_test} --mode ${_m} --pause-ms 1500)
        # A room the second player opens, then one the first does.
        add_test(NAME link.rfu.${_m}.swap
            COMMAND ${_link_rfu_test} --mode ${_m} --swap --rounds 60)
        set_tests_properties(link.rfu.${_m} link.rfu.${_m}.pause
            link.rfu.${_m}.swap PROPERTIES
            LABELS "link" TIMEOUT 180)
    endforeach()
    add_test(NAME link.rfu.socket.latency
        COMMAND ${_link_rfu_test} --mode socket --latency-ms 100)
    add_test(NAME link.rfu.socket.latency.pause
        COMMAND ${_link_rfu_test} --mode socket --latency-ms 100
            --pause-ms 1500)
    add_test(NAME link.rfu.socket.internet
        COMMAND ${_link_rfu_test} --mode socket
            --net ${VBAM_LINK_TEST_NET_INTERNET})
    add_test(NAME link.rfu.socket.internet.pause
        COMMAND ${_link_rfu_test} --mode socket
            --net ${VBAM_LINK_TEST_NET_INTERNET} --pause-ms 1500)
    # The rough path's stalls slow the session to a few frames a second.
    add_test(NAME link.rfu.socket.rough
        COMMAND ${_link_rfu_test} --mode socket
            --net ${VBAM_LINK_TEST_NET_ROUGH} --rounds 60)
    # Every message split across reads and nothing else: the client took a
    # frame's first bytes for none and ran its exchange without the data.
    add_test(NAME link.rfu.socket.split
        COMMAND ${_link_rfu_test} --mode socket --net frag=0)
    set_tests_properties(link.rfu.socket.latency link.rfu.socket.latency.pause
        link.rfu.socket.internet link.rfu.socket.internet.pause
        link.rfu.socket.rough link.rfu.socket.split
        PROPERTIES LABELS "link" TIMEOUT 180)
    # Three or four players in one room (--players): every child's packets
    # must cross once and in order, over IPC and sockets; with one child
    # stopping for 1.5 s, one leaving mid-session, and over an Internet's
    # conditions and junk on the wire.
    foreach(_m ipc socket)
        foreach(_p 3 4)
            add_test(NAME link.rfu.${_m}.players${_p}
                COMMAND ${_link_rfu_test} --mode ${_m} --players ${_p})
        endforeach()
        add_test(NAME link.rfu.${_m}.players4.pause
            COMMAND ${_link_rfu_test} --mode ${_m} --players 4 --pause-ms 1500)
        add_test(NAME link.rfu.${_m}.players4.drop
            COMMAND ${_link_rfu_test} --mode ${_m} --players 4 --drop-child 1
                --rounds 60)
    endforeach()
    add_test(NAME link.rfu.socket.players4.internet
        COMMAND ${_link_rfu_test} --mode socket --players 4 --rounds 60
            --net ${VBAM_LINK_TEST_NET_INTERNET})
    add_test(NAME link.rfu.socket.players4.junk
        COMMAND ${_link_rfu_test} --mode socket --players 4 --rounds 60)
    set_tests_properties(link.rfu.ipc.players3 link.rfu.ipc.players4
        link.rfu.socket.players3 link.rfu.socket.players4
        link.rfu.ipc.players4.pause link.rfu.socket.players4.pause
        link.rfu.socket.players4.internet
        PROPERTIES LABELS "link" TIMEOUT 180)
    set_tests_properties(link.rfu.ipc.players4.drop
        link.rfu.socket.players4.drop
        PROPERTIES LABELS "link" TIMEOUT 120)
    set_tests_properties(link.rfu.socket.players4.junk PROPERTIES
        LABELS "link" TIMEOUT 120 ENVIRONMENT "VBAM_LINK_TEST_JUNK=3")
    foreach(_b ${_link_breaks})
        string(REGEX REPLACE "=.*" "" _bn "${_b}")
        add_test(NAME link.rfu.socket.path_break.${_bn}
            COMMAND ${_link_rfu_test} --mode socket --rounds 100000
                --net delay=20,${_b})
        set_tests_properties(link.rfu.socket.path_break.${_bn} PROPERTIES
            LABELS "link" TIMEOUT 120)
    endforeach()
    message(VERBOSE "vbam-core test: link.* two-process tests enabled")
endif()

# The test runners must inherit the global LTO setting rather than force it
# off: they link vbam-core, whose archive holds LLVM bitcode when LTO is on.
# Linking a bitcode archive into a non-LTO executable makes the clang driver
# skip the LTO plugin, so GNU ld (bfd) rejects it with "file format not
# recognized". Keeping them consistent with the library avoids the mismatch
# (and with lld/gold the plugin would run at link time anyway, so forcing IPO
# off here saved nothing).

# -----------------------------------------------------------------------------
# Test ROM integration
#
# The runners need third-party ROM blobs. mGBA's suite.gba (with its
# suite.sav SRAM baseline) is vendored in this directory and copied into
# the build tree, so gba.suite runs everywhere by default, and so are the
# mooneye-test-suite acceptance ROMs (mooneye/), for gb.mooneye. Blargg's
# gb-test-roms are not bundled for licensing reasons; there are two
# ways to enable gb.blargg:
#
# 1. Auto-fetch from upstream:
#
#       cmake -DFETCH_TEST_ROMS=ON ...
#
#    clones Blargg's gb-test-roms (`github.com/retrio/gb-test-roms`)
#    into the build tree at configure time and points the per-suite
#    path variables at them automatically.
#
# 2. Point at a pre-installed local copy:
#
#       TEST_GB_ROMS     — directory containing Blargg's
#                               gb-test-roms (https://github.com/retrio/
#                               gb-test-roms). Run with gb_suite_runner.
#
#       TEST_GB_MTS_ROMS — extracted mts-*/acceptance directory of
#                               gekkio's mooneye-test-suite, instead of
#                               the vendored mooneye/acceptance. Run
#                               with gb_suite_runner.
#
#       TEST_GBA_ROM     — full path to a different mGBA suite.gba
#                               than the vendored one. Run with
#                               suite_runner.
#
#       TEST_GBA_BIOS    — optional GBA BIOS for suite_runner. If
#                               unset, `--hle` is used instead.
#
#       TEST_GB_CGB_BIOS — optional CGB boot ROM for gb_suite_runner.
#       TEST_GB_DMG_BIOS — optional DMG boot ROM for gb_suite_runner.
#
# Each test is registered only if its required ROM(s) exist. If they
# don't, the test is logged as skipped at configure time and CTest
# reports nothing for it.
#
# Rebuilding the vendored suite.gba from upstream (mgba-emu/suite) with a
# build-local devkitPro toolchain is opt-in: -DUPDATE_SUITE_ROM=ON clones
# the source, provisions the toolchain and compiles a fresh suite.gba into
# the build tree, then copies it — and a suite.sav regenerated from it —
# back over the vendored pair for a follow-up commit. The vendored binary
# stays the default because cycle-sensitive sub-tests (hblankBit,
# dmaPrefetch::Break) are tuned to its exact compiler output; a fresh
# devkitARM build drifts expected vs measured by 1-2 cycles per polling
# iteration.
# -----------------------------------------------------------------------------

option(FETCH_TEST_ROMS
       "Download GB accuracy test ROMs from their upstream repos at configure time and point the test infrastructure at them"
       OFF)

option(UPDATE_SUITE_ROM
       "Rebuild mGBA's suite.gba from upstream (mgba-emu/suite) with a build-local devkitPro toolchain instead of using the vendored copy, and copy the fresh ROM and its regenerated .sav over the vendored pair"
       OFF)

if(UPDATE_SUITE_ROM)
    include(GbaSuiteRom)
    vbam_update_mgba_suite()
endif()

# The vendored suite.gba/suite.sav pair: always the source of the ROM the
# runner is pointed at, unless UPDATE_SUITE_ROM rebuilt it (then the
# regenerated pair in the build tree is what got copied over the vendored
# one). Copy both into the build tree so the runner never writes next to
# the source tree's checkout.
set(_vbam_vendored_gba "${CMAKE_CURRENT_SOURCE_DIR}/suite.gba")
set(_vbam_vendored_sav "${CMAKE_CURRENT_SOURCE_DIR}/suite.sav")
if(EXISTS "${_vbam_vendored_gba}")
    # Copy unconditionally: UPDATE_SUITE_ROM may have replaced the vendored
    # pair with a freshly built one, and the runner should always see the
    # current source-tree contents.
    configure_file("${_vbam_vendored_gba}"
                   "${CMAKE_CURRENT_BINARY_DIR}/suite.gba" COPYONLY)
    if(EXISTS "${_vbam_vendored_sav}")
        configure_file("${_vbam_vendored_sav}"
                       "${CMAKE_CURRENT_BINARY_DIR}/suite.sav" COPYONLY)
    endif()
    if(NOT DEFINED TEST_GBA_ROM)
        set(TEST_GBA_ROM "${CMAKE_CURRENT_BINARY_DIR}/suite.gba"
            CACHE FILEPATH "mGBA suite.gba for the suite_runner test" FORCE)
    endif()

    # UPDATE_SUITE_ROM: once suite_runner is linked, run it over the fresh
    # ROM and copy the regenerated SRAM over the vendored suite.sav (see
    # cmake/UpdateSuiteSav.cmake; the fresh suite.gba was copied over the
    # vendored one at configure time by cmake/GbaSuiteRom.cmake).
    if(UPDATE_SUITE_ROM AND VBAM_SUITE_UPDATE_FRESH_ROM)
        add_custom_command(TARGET suite_runner POST_BUILD
            COMMAND "${CMAKE_COMMAND}"
                -D "RUNNER=$<TARGET_FILE:suite_runner>"
                -D "FRESH_ROM=${VBAM_SUITE_UPDATE_FRESH_ROM}"
                -D "BUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}"
                -D "VENDORED_DIR=${VBAM_SUITE_UPDATE_VENDORED_DIR}"
                -P "${CMAKE_SOURCE_DIR}/cmake/UpdateSuiteSav.cmake"
            COMMENT "UPDATE_SUITE_ROM: regenerating suite.sav"
            VERBATIM)
    endif()
endif()

if(FETCH_TEST_ROMS)
    set(_vbam_roms_dir "${CMAKE_BINARY_DIR}/_test_roms")
    file(MAKE_DIRECTORY "${_vbam_roms_dir}")

    # Blargg's gb-test-roms (retrio mirror — official Blargg site is dead).
    # We use FetchContent to clone the repo so a single git index update
    # picks up new test additions; the populated source dir holds the
    # ROMs directly (no build needed).
    include(FetchContent)
    FetchContent_Declare(
        vbam_blargg_gb_test_roms
        GIT_REPOSITORY https://github.com/retrio/gb-test-roms.git
        GIT_TAG        master
        SOURCE_DIR     "${_vbam_roms_dir}/gb-test-roms"
    )
    FetchContent_MakeAvailable(vbam_blargg_gb_test_roms)
    if(NOT DEFINED TEST_GB_ROMS)
        set(TEST_GB_ROMS "${_vbam_roms_dir}/gb-test-roms" CACHE PATH
            "Auto-fetched Blargg gb-test-roms")
    endif()
endif()

# Resolve a path from CMake cache → env var → empty.
function(_vbam_resolve_test_path var_name env_name doc)
    if(NOT DEFINED ${var_name})
        set(_v "$ENV{${env_name}}")
        if(NOT "${_v}" STREQUAL "")
            set(${var_name} "${_v}" CACHE PATH "${doc}")
        endif()
    endif()
endfunction()

_vbam_resolve_test_path(TEST_GB_ROMS    TEST_GB_ROMS
    "Directory holding Blargg gb-test-roms for the gb_suite_runner test")
_vbam_resolve_test_path(TEST_GBA_ROM    TEST_GBA_ROM
    "Path to mGBA suite.gba for the suite_runner test")
_vbam_resolve_test_path(TEST_GBA_BIOS   TEST_GBA_BIOS
    "Optional GBA BIOS for suite_runner (otherwise HLE)")
_vbam_resolve_test_path(TEST_GB_CGB_BIOS TEST_GB_CGB_BIOS
    "Optional CGB boot ROM (2304 bytes) for gb_suite_runner")
_vbam_resolve_test_path(TEST_GB_DMG_BIOS TEST_GB_DMG_BIOS
    "Optional DMG boot ROM (256 bytes) for gb_suite_runner")

# Pass-count baselines for CI. The runners exit 0 if the actual PASS
# count is >= the floor below, else exit 2 (regression). These floors
# are the empirically-stable PASS counts in the current tree; bump
# them in lockstep with any improvement so a regression actually fails
# CI. They can be overridden with -DTEST_GBA_MIN_PASS=… etc.
if(NOT DEFINED TEST_GBA_MIN_PASS)
    # 6760 of 7017 after the timer prescaler-phase / IRQ-latency-split /
    # GamePak-prefetch work (see the test-suite-accuracy commits).
    # Remaining known-failing groups: timer count-up value freezes and
    # part of the sums (~219), Timing C-loop/CpuSet (32), misc-edge
    # DMA-prefetch + H-blank flips (8), one period-1 Timer IRQ boundary.
    set(TEST_GBA_MIN_PASS 6760 CACHE STRING
        "Floor PASS count for the GBA accuracy suite")
endif()
if(NOT DEFINED TEST_GB_MIN_PASS)
    # 58 of 58. oam_bug 7-timing_effect's single-ROM print buffer is
    # unbounded and self-corrupts under correct OAM-bug emulation; the
    # runner repairs that ROM defect at load time (see
    # patch_blargg_text_out_overflow in gb_suite_runner.cpp), letting
    # the ROM's own CRC check verify the emulation and report Passed.
    set(TEST_GB_MIN_PASS 58 CACHE STRING
        "Floor PASS count for the Blargg gb-test-roms suite")
endif()
if(NOT DEFINED TEST_GB_MTS_MIN_PASS)
    # 75 of 75 mooneye-test-suite acceptance ROMs (mts-20240926-1737)
    # as of 2026-08-22: interrupt dispatch, boot state (DIV phase, IO
    # values, the DMG boot-ding channel state), IO read masks, the
    # TIMA reload window, timed OAM DMA with per-access instruction
    # cycles, SCX/sprite mode-3 penalties, LCD-on glitch line, STAT
    # line persistence across LCD off/on, the vblank-entry OAM STAT
    # pulse and the boot-aligned serial clock.
    set(TEST_GB_MTS_MIN_PASS 75 CACHE STRING
        "Floor PASS count for the mooneye-test-suite acceptance ROMs")
endif()

# When cross-compiling (e.g. ARM64 on an x64 CI host) the runners still
# build — which validates linking — but the host can't launch them, so
# ctest would report BAD_COMMAND / "Process not started". Skip registering
# the tests in that case.
if(CMAKE_CROSSCOMPILING)
    message(STATUS
        "vbam-core test: cross-compiling — accuracy suites will not be registered")
    return()
endif()

# GBA accuracy suite (mGBA suite.gba). The vendored pair is copied into the
# build tree at configure time, so this exists by default; a user-supplied
# TEST_GBA_ROM overrides it.
if(TEST_GBA_ROM AND EXISTS "${TEST_GBA_ROM}")
    set(_gba_args "--min-pass" "${TEST_GBA_MIN_PASS}")
    if(TEST_GBA_BIOS AND EXISTS "${TEST_GBA_BIOS}")
        list(APPEND _gba_args "--bios" "${TEST_GBA_BIOS}")
    else()
        list(APPEND _gba_args "--hle")
    endif()
    list(APPEND _gba_args "${TEST_GBA_ROM}")
    add_test(NAME gba.suite
             COMMAND suite_runner ${_gba_args})
    # 1800s (30 min) accommodates Ubuntu/clang/debug CI runners with
    # sanitizers enabled — the suite's ~8M memory accesses make it
    # significantly slower under ASAN/UBSAN. Mac/clang/debug runs in
    # under 5s, so this is purely a CI safety margin.
    set_tests_properties(gba.suite PROPERTIES
        LABELS "gba;accuracy"
        TIMEOUT 1800)
    message(STATUS "vbam-core test: gba.suite enabled "
        "(rom=${TEST_GBA_ROM} floor=${TEST_GBA_MIN_PASS})")
else()
    message(VERBOSE
        "vbam-core test: gba.suite SKIPPED — set TEST_GBA_ROM to enable")
endif()

# GB / GBC / SGB suite (Blargg's gb-test-roms)
if(TEST_GB_ROMS AND IS_DIRECTORY "${TEST_GB_ROMS}")
    set(_gb_args "--min-pass" "${TEST_GB_MIN_PASS}")
    if(TEST_GB_CGB_BIOS AND EXISTS "${TEST_GB_CGB_BIOS}")
        list(APPEND _gb_args "--cgb-bios" "${TEST_GB_CGB_BIOS}")
    endif()
    if(TEST_GB_DMG_BIOS AND EXISTS "${TEST_GB_DMG_BIOS}")
        list(APPEND _gb_args "--dmg-bios" "${TEST_GB_DMG_BIOS}")
    endif()
    list(APPEND _gb_args "${TEST_GB_ROMS}")
    add_test(NAME gb.blargg
             COMMAND gb_suite_runner ${_gb_args})
    set_tests_properties(gb.blargg PROPERTIES
        LABELS "gb;accuracy"
        TIMEOUT 1200)
    message(STATUS "vbam-core test: gb.blargg enabled "
        "(roms=${TEST_GB_ROMS} floor=${TEST_GB_MIN_PASS})")
else()
    message(VERBOSE
        "vbam-core test: gb.blargg SKIPPED — set TEST_GB_ROMS to enable")
endif()

# GB accuracy suite (gekkio's mooneye-test-suite acceptance ROMs). The
# acceptance set is vendored in mooneye/acceptance (MIT, see
# mooneye/README.md), so this runs by default; TEST_GB_MTS_ROMS
# points it at another extracted mts-*/acceptance directory instead. The
# runner's mooneye detection keys off the "mooneye" / "mts-" path
# component and the Fibonacci serial-byte protocol. The ROMs report their
# result over the serial port, which is compiled out with ENABLE_LINK off,
# so the suite only runs with the link.
if(NOT TEST_GB_MTS_ROMS
        AND IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/mooneye/acceptance")
    set(TEST_GB_MTS_ROMS "${CMAKE_CURRENT_SOURCE_DIR}/mooneye/acceptance")
endif()
if(ENABLE_LINK AND TEST_GB_MTS_ROMS AND IS_DIRECTORY "${TEST_GB_MTS_ROMS}")
    add_test(NAME gb.mooneye
             COMMAND gb_suite_runner
                     "--min-pass" "${TEST_GB_MTS_MIN_PASS}"
                     "${TEST_GB_MTS_ROMS}")
    set_tests_properties(gb.mooneye PROPERTIES
        LABELS "gb;accuracy"
        TIMEOUT 1200)
    message(STATUS "vbam-core test: gb.mooneye enabled "
        "(roms=${TEST_GB_MTS_ROMS} floor=${TEST_GB_MTS_MIN_PASS})")

    # The same ROMs with a Game Boy link up, over IPC and over TCP on
    # 127.0.0.1, to a second gb_suite_runner process running an echo
    # program on external clock: a connected link must not change how a
    # single console behaves (same floor), and every serial byte must make
    # the round trip to the peer and back intact.
    if((UNIX OR WIN32) AND NOT ANDROID)
        foreach(_mode ipc socket)
            add_test(NAME gb.mooneye.link.${_mode}
                     COMMAND gb_suite_runner
                             "--min-pass" "${TEST_GB_MTS_MIN_PASS}"
                             "--link" "${_mode}"
                             "${TEST_GB_MTS_ROMS}")
            set_tests_properties(gb.mooneye.link.${_mode} PROPERTIES
                LABELS "gb;accuracy;link"
                TIMEOUT 600)
        endforeach()
        # With the link's trace, which ctest shows if it fails: on a CI Mac
        # the master's link once came up while its peer's connect ran out.
        set_tests_properties(gb.mooneye.link.socket PROPERTIES
            ENVIRONMENT "VBAM_TRACE_CABLE=1")
    endif()
else()
    message(VERBOSE
        "vbam-core test: gb.mooneye SKIPPED — needs ENABLE_LINK and TEST_GB_MTS_ROMS")
endif()

# Button press mode (src/core/gba/linkButtons.h): every scenario below that
# plays its game for real runs in it as well (.buttons). Player 0's process
# is the server, and runs player 1's game too, in a thread; player 1's
# process steps that game over the connection, reads its memory for the
# script and dumps the picture it receives.
set(_rom_link_modes ipc socket buttons)
# The runner's arguments for a mode: for buttons, a pace (3x real time):
# player 1's game is stepped over the connection, slower than player 0's
# runs unthrottled, and the scripts' frame limits assume the two keep about
# in step, as two emulators at full speed do.
function(vbam_link_mode_arg out mode)
    if(mode STREQUAL "buttons")
        set(${out} --pace 3 PARENT_SCOPE)
    else()
        set(${out} "" PARENT_SCOPE)
    endif()
endfunction()

# And with the test suite ROM, which ships with the tests, so that it runs
# everywhere: over the cable, the Wireless Adapter, and the cable 50 ms each
# way. The picture arrives and memory reads come back
# (link_buttons_gba.script); link.buttons.gb is the Game Boy's.
if(TARGET emerald_link_runner)
    foreach(_variant cable rfu latency)
        set(_link ${_variant})
        set(_net)
        if(_variant STREQUAL "latency")
            set(_link cable)
            set(_net --latency-ms 50)
        endif()
        set(_dump "${CMAKE_CURRENT_BINARY_DIR}/buttons-gba-${_variant}")
        file(MAKE_DIRECTORY "${_dump}")
        add_test(NAME link.buttons.gba.${_variant}
                 COMMAND emerald_link_runner --mode buttons --link ${_link} ${_net}
                     --rom "${CMAKE_CURRENT_SOURCE_DIR}/suite.gba"
                     --savetype 2 --no-rtc --sav0 none --sav1 none
                     --script0 "${CMAKE_CURRENT_SOURCE_DIR}/link_buttons_gba.script"
                     --script1 "${CMAKE_CURRENT_SOURCE_DIR}/link_buttons_gba.script"
                     --dump "${_dump}" --speed 0 --timeout 2000)
        set_tests_properties(link.buttons.gba.${_variant} PROPERTIES
            LABELS "link" TIMEOUT 300)
    endforeach()

    # The client in real time, as the frontends run it, over a path that
    # holds the frames up now and then: they arrive, are shown, and the
    # playout's counts are printed (link_playout_tests has its behaviour).
    set(_dump "${CMAKE_CURRENT_BINARY_DIR}/buttons-gba-live")
    file(MAKE_DIRECTORY "${_dump}")
    add_test(NAME link.buttons.gba.live
             COMMAND emerald_link_runner --mode buttons --link cable --live
                 --net "up=20,down=20,jitter=10,stall=50/500"
                 --rom "${CMAKE_CURRENT_SOURCE_DIR}/suite.gba"
                 --savetype 2 --no-rtc --sav0 none --sav1 none
                 --script0 "${CMAKE_CURRENT_SOURCE_DIR}/link_buttons_gba.script"
                 --script1 "${CMAKE_CURRENT_SOURCE_DIR}/link_buttons_gba_live.script"
                 --dump "${_dump}" --speed 1 --timeout 2000)
    set_tests_properties(link.buttons.gba.live PROPERTIES
        LABELS "link" TIMEOUT 300)

    # Player 1's battery save goes to the server and comes back (save); with
    # player 1's game patched into another one, it does neither (other); and
    # with the connection cut in the middle, the client comes back to the
    # session, and the save still comes back (reconnect).
    string(REPEAT "VBAMSAVE" 4096 _save)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/link_buttons_gba.sav" "${_save}")
    foreach(_variant save other reconnect)
        set(_patch)
        if(_variant STREQUAL "other")
            set(_patch --host-patch "${CMAKE_CURRENT_SOURCE_DIR}/link_buttons_title.ips")
        endif()
        set(_dump "${CMAKE_CURRENT_BINARY_DIR}/buttons-gba-${_variant}")
        file(MAKE_DIRECTORY "${_dump}")
        add_test(NAME link.buttons.gba.${_variant}
                 COMMAND emerald_link_runner --mode buttons --link cable ${_patch}
                     --rom "${CMAKE_CURRENT_SOURCE_DIR}/suite.gba"
                     --savetype 2 --no-rtc --sav0 none
                     --sav1 "${CMAKE_CURRENT_BINARY_DIR}/link_buttons_gba.sav"
                     --script0 "${CMAKE_CURRENT_SOURCE_DIR}/link_buttons_gba.script"
                     --script1 "${CMAKE_CURRENT_SOURCE_DIR}/link_buttons_gba_${_variant}.script"
                     --dump "${_dump}" --speed 0 --timeout 2000)
        set_tests_properties(link.buttons.gba.${_variant} PROPERTIES
            LABELS "link" TIMEOUT 300)
    endforeach()
endif()

# Pokémon Emerald two-process link sessions over IPC and sockets: a trade
# in the Trade Center and a single battle in the Colosseum
# (link.emerald.{trade,battle}.{ipc,socket}). Played for real they need the
# commercial ROM, which cannot be bundled: set TEST_EMERALD_ROM. Without
# it the same tests replay recordings of those sessions
# (emerald_{trade,battle}_p{0,1}.linktrace.gz): each side makes the game's
# register writes at the recorded times, and every transfer must deliver
# what it delivered in the game. link.emerald.{trade,battle}.socket.latency
# replays them over a link 50 ms each way, keeping 20 transfers of each
# session (a transfer costs a round trip; a whole trade would take half an
# hour), with or without the ROM. With the ROM the scenarios also run over
# the Wireless Adapter (link.emerald.{trade,battle}.rfu.{ipc,socket}); they
# have no recordings, as the adapter's emulation is not deterministic:
# without the ROM the adapter's link is tested by link_rfu_runner
# (link.rfu.*) instead.
# The battery save and the input scripts are vendored next to this file
# (see emerald-fixtures.md); both players boot from the same save, which
# the runner loads read-only. The cache vars override the vendored
# defaults:
#
#   TEST_EMERALD_ROM      — path to the Emerald ROM (required)
#   TEST_EMERALD_SAV0/1   — per-player battery saves
#                                (default: emerald.sav)
#   TEST_EMERALD_SCRIPTS  — directory containing the
#                                emerald_{trade,battle}_p{0,1}.script and
#                                emerald_rfu_{trade,battle}_p{0,1}.script
#                                scenarios and the scripts they include
#                                (default: this directory)
set(_emerald_sav0 "${TEST_EMERALD_SAV0}")
if(NOT _emerald_sav0)
    set(_emerald_sav0 "${CMAKE_CURRENT_SOURCE_DIR}/emerald.sav")
endif()
set(_emerald_sav1 "${TEST_EMERALD_SAV1}")
if(NOT _emerald_sav1)
    set(_emerald_sav1 "${CMAKE_CURRENT_SOURCE_DIR}/emerald.sav")
endif()
set(_emerald_scripts "${TEST_EMERALD_SCRIPTS}")
if(NOT _emerald_scripts)
    set(_emerald_scripts "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
if(ENABLE_LINK AND (UNIX OR WIN32) AND NOT ANDROID
        AND NOT CMAKE_CROSSCOMPILING
        AND TEST_EMERALD_ROM AND EXISTS "${TEST_EMERALD_ROM}"
        AND EXISTS "${_emerald_sav0}" AND EXISTS "${_emerald_sav1}"
        AND EXISTS "${_emerald_scripts}/emerald_club.script")
    foreach(_scenario trade battle)
        foreach(_mode ${_rom_link_modes})
            vbam_link_mode_arg(_mode_args ${_mode})
            # Per-test dump directory: the runner names its frames by
            # player and frame number only.
            set(_dump "${CMAKE_CURRENT_BINARY_DIR}/emerald-${_scenario}-${_mode}")
            file(MAKE_DIRECTORY "${_dump}")
            add_test(NAME link.emerald.${_scenario}.${_mode}
                     COMMAND emerald_link_runner --mode ${_mode} ${_mode_args}
                         --rom "${TEST_EMERALD_ROM}"
                         --sav0 "${_emerald_sav0}"
                         --sav1 "${_emerald_sav1}"
                         --script0 "${_emerald_scripts}/emerald_${_scenario}_p0.script"
                         --script1 "${_emerald_scripts}/emerald_${_scenario}_p1.script"
                         --dump "${_dump}"
                         --speed 0 --timeout 2000)
            set_tests_properties(link.emerald.${_scenario}.${_mode} PROPERTIES
                LABELS "link;emerald" TIMEOUT 600)

            # The same session over the Wireless Adapter: the desk runs
            # the Direct Corner, player 0 leads the group and player 1
            # joins it (emerald_rfu_*.script).
            set(_dump "${CMAKE_CURRENT_BINARY_DIR}/emerald-${_scenario}-rfu-${_mode}")
            file(MAKE_DIRECTORY "${_dump}")
            add_test(NAME link.emerald.${_scenario}.rfu.${_mode}
                     COMMAND emerald_link_runner --mode ${_mode} ${_mode_args} --link rfu
                         --rom "${TEST_EMERALD_ROM}"
                         --sav0 "${_emerald_sav0}"
                         --sav1 "${_emerald_sav1}"
                         --script0 "${_emerald_scripts}/emerald_rfu_${_scenario}_p0.script"
                         --script1 "${_emerald_scripts}/emerald_rfu_${_scenario}_p1.script"
                         --dump "${_dump}"
                         --speed 0 --timeout 2000)
            set_tests_properties(link.emerald.${_scenario}.rfu.${_mode} PROPERTIES
                LABELS "link;emerald" TIMEOUT 600)
        endforeach()
    endforeach()
    # Over a network's latency the adapter's own protocol is played by
    # link_rfu_runner (link.rfu.socket.*); the games' whole sessions over it
    # took three to six minutes each, and the rollback link plays them.
    # The wireless ones over the rollback link: as they are, 40 ms each way at
    # real time, and with frames run again (VBAM_ROLLBACK_CHECK, below).
    foreach(_scenario trade battle)
        vbam_link_rollback_tests(link.emerald.${_scenario}.rfu.rollback emerald
            emerald_link_runner --link rfu
                --rom "${TEST_EMERALD_ROM}"
                --sav0 "${_emerald_sav0}"
                --sav1 "${_emerald_sav1}"
                --script0 "${_emerald_scripts}/emerald_rfu_${_scenario}_p0.script"
                --script1 "${_emerald_scripts}/emerald_rfu_${_scenario}_p1.script")
    endforeach()
    # The cable sessions over the rollback link (doc/link-rollback.md): as
    # fast as they run, and at real time 40 ms each way, which must average
    # 55 frames a second; some seconds of a trade, which nothing can guess,
    # are slower.
    foreach(_scenario trade battle)
        set(_dump "${CMAKE_CURRENT_BINARY_DIR}/emerald-${_scenario}-rollback")
        file(MAKE_DIRECTORY "${_dump}")
        add_test(NAME link.emerald.${_scenario}.rollback
                 COMMAND emerald_link_runner --mode rollback
                     --rom "${TEST_EMERALD_ROM}"
                     --sav0 "${_emerald_sav0}"
                     --sav1 "${_emerald_sav1}"
                     --script0 "${_emerald_scripts}/emerald_${_scenario}_p0.script"
                     --script1 "${_emerald_scripts}/emerald_${_scenario}_p1.script"
                     --dump "${_dump}"
                     --speed 0 --timeout 2000)
        set(_dump "${CMAKE_CURRENT_BINARY_DIR}/emerald-${_scenario}-rollback-latency")
        file(MAKE_DIRECTORY "${_dump}")
        add_test(NAME link.emerald.${_scenario}.rollback.latency
                 COMMAND emerald_link_runner --mode rollback
                     --rom "${TEST_EMERALD_ROM}"
                     --sav0 "${_emerald_sav0}"
                     --sav1 "${_emerald_sav1}"
                     --script0 "${_emerald_scripts}/emerald_${_scenario}_p0.script"
                     --script1 "${_emerald_scripts}/emerald_${_scenario}_p1.script"
                     --dump "${_dump}" --latency-ms 40
                     --speed 1 --min-avg-fps 55 --timeout 2000)
        # And going back 2 frames every 2 on top of the link's own going
        # back (VBAM_ROLLBACK_CHECK, linkRollback.cpp): the frames run again
        # must leave the game exactly where it was, through the save the
        # trade writes too.
        set(_dump "${CMAKE_CURRENT_BINARY_DIR}/emerald-${_scenario}-rollback-check")
        file(MAKE_DIRECTORY "${_dump}")
        add_test(NAME link.emerald.${_scenario}.rollback.check
                 COMMAND emerald_link_runner --mode rollback
                     --rom "${TEST_EMERALD_ROM}"
                     --sav0 "${_emerald_sav0}"
                     --sav1 "${_emerald_sav1}"
                     --script0 "${_emerald_scripts}/emerald_${_scenario}_p0.script"
                     --script1 "${_emerald_scripts}/emerald_${_scenario}_p1.script"
                     --dump "${_dump}"
                     --speed 0 --timeout 2000)
        set_tests_properties(link.emerald.${_scenario}.rollback.check
            PROPERTIES ENVIRONMENT "VBAM_ROLLBACK_CHECK=2")
        # At real time over the path as it is, for the runs between two
        # hosts (link_two_hosts.py), where the path is the network's: the
        # proxy of the .latency test carries the connection only, so the
        # link's datagrams do not run there. And the same without the
        # datagrams, to tell what they do over a path that loses packets.
        set(_dump "${CMAKE_CURRENT_BINARY_DIR}/emerald-${_scenario}-rollback-paced")
        file(MAKE_DIRECTORY "${_dump}" "${_dump}-tcp")
        add_test(NAME link.emerald.${_scenario}.rollback.paced
                 COMMAND emerald_link_runner --mode rollback
                     --rom "${TEST_EMERALD_ROM}"
                     --sav0 "${_emerald_sav0}"
                     --sav1 "${_emerald_sav1}"
                     --script0 "${_emerald_scripts}/emerald_${_scenario}_p0.script"
                     --script1 "${_emerald_scripts}/emerald_${_scenario}_p1.script"
                     --dump "${_dump}"
                     --speed 1 --min-fps 1 --timeout 2000)
        add_test(NAME link.emerald.${_scenario}.rollback.paced.tcp
                 COMMAND emerald_link_runner --mode rollback
                     --rom "${TEST_EMERALD_ROM}"
                     --sav0 "${_emerald_sav0}"
                     --sav1 "${_emerald_sav1}"
                     --script0 "${_emerald_scripts}/emerald_${_scenario}_p0.script"
                     --script1 "${_emerald_scripts}/emerald_${_scenario}_p1.script"
                     --dump "${_dump}-tcp"
                     --speed 1 --min-fps 1 --timeout 2000)
        set_tests_properties(link.emerald.${_scenario}.rollback.paced.tcp
            PROPERTIES ENVIRONMENT "VBAM_LINK_DATAGRAMS=0")
        set_tests_properties(link.emerald.${_scenario}.rollback
            link.emerald.${_scenario}.rollback.latency
            link.emerald.${_scenario}.rollback.check
            link.emerald.${_scenario}.rollback.paced
            link.emerald.${_scenario}.rollback.paced.tcp
            PROPERTIES LABELS "link;emerald;rollback" TIMEOUT 1200)
    endforeach()
    message(STATUS "vbam-core test: link.emerald.* enabled")
elseif(TARGET emerald_link_runner)
    foreach(_scenario trade battle)
        foreach(_mode ipc socket)
            add_test(NAME link.emerald.${_scenario}.${_mode}
                     COMMAND emerald_link_runner --mode ${_mode}
                         --replay "${CMAKE_CURRENT_SOURCE_DIR}/emerald_${_scenario}"
                         --speed 0 --timeout 2000)
            set_tests_properties(link.emerald.${_scenario}.${_mode} PROPERTIES
                LABELS "link;emerald" TIMEOUT 300)
        endforeach()
    endforeach()
    message(VERBOSE "vbam-core test: link.emerald.* replay recordings; set "
        "TEST_EMERALD_ROM to play them")
endif()
if(TARGET emerald_link_runner)
    foreach(_scenario trade battle)
        add_test(NAME link.emerald.${_scenario}.socket.latency
                 COMMAND emerald_link_runner --mode socket
                     --replay "${CMAKE_CURRENT_SOURCE_DIR}/emerald_${_scenario}"
                     --session-transfers 20 --latency-ms 50
                     --speed 0 --timeout 2000)
        # And over a typical Internet path (VBAM_LINK_TEST_NET_INTERNET).
        add_test(NAME link.emerald.${_scenario}.socket.internet
                 COMMAND emerald_link_runner --mode socket
                     --replay "${CMAKE_CURRENT_SOURCE_DIR}/emerald_${_scenario}"
                     --session-transfers 20
                     --net ${VBAM_LINK_TEST_NET_INTERNET}
                     --speed 0 --timeout 2000)
        set_tests_properties(link.emerald.${_scenario}.socket.latency
            link.emerald.${_scenario}.socket.internet
            PROPERTIES LABELS "link;emerald" TIMEOUT 300)
    endforeach()
endif()
# Advance Wars two-process link session: a Multi-Pak link battle, over IPC
# and sockets (link.advancewars.versus.{ipc,socket}), run by
# emerald_link_runner as the Emerald sessions are. Both players boot their
# own fixture save (advancewars_p0.sav, TEST; advancewars_p1.sav, PEER),
# exchange names in the lobby, and each moves a unit and ends its turn;
# each side checks the partner's name and move as they arrived over the
# link, and that both reach day 2 (advancewars-fixtures.md). Played for
# real it needs the commercial ROM: set TEST_ADVANCE_WARS_ROM to a US
# Advance Wars (AWRE). Without it the same tests replay the recording of
# that session (advancewars_versus_p{0,1}.linktrace.gz).
# link.advancewars.versus.socket.latency replays it over a link 50 ms each
# way, keeping the first 400 transfers (the lobby and the names) of its
# ~4100: each costs a round trip. The game has no Wireless Adapter
# support, and its Single-Pak (download) play needs a BIOS-booted second
# GBA with no cartridge, which the runner does not emulate.
#
#   TEST_ADVANCE_WARS_ROM     — path to the Advance Wars ROM
#   TEST_ADVANCE_WARS_SCRIPTS — directory with the scripts and saves
#                                    (default: this directory)
set(_advancewars_dir "${TEST_ADVANCE_WARS_SCRIPTS}")
if(NOT _advancewars_dir)
    set(_advancewars_dir "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
if(TARGET emerald_link_runner
        AND TEST_ADVANCE_WARS_ROM AND EXISTS "${TEST_ADVANCE_WARS_ROM}"
        AND EXISTS "${_advancewars_dir}/advancewars_link.script")
    foreach(_mode ${_rom_link_modes})
        vbam_link_mode_arg(_mode_args ${_mode})
        set(_dump "${CMAKE_CURRENT_BINARY_DIR}/advancewars-versus-${_mode}")
        file(MAKE_DIRECTORY "${_dump}")
        add_test(NAME link.advancewars.versus.${_mode}
                 COMMAND emerald_link_runner --mode ${_mode} ${_mode_args}
                     --rom "${TEST_ADVANCE_WARS_ROM}" --no-rtc
                     --sav0 "${_advancewars_dir}/advancewars_p0.sav"
                     --sav1 "${_advancewars_dir}/advancewars_p1.sav"
                     --script0 "${_advancewars_dir}/advancewars_versus_p0.script"
                     --script1 "${_advancewars_dir}/advancewars_versus_p1.script"
                     --dump "${_dump}"
                     --speed 0 --timeout 2000)
        set_tests_properties(link.advancewars.versus.${_mode} PROPERTIES
            LABELS "link;advancewars" TIMEOUT 600)
    endforeach()
    # And over the rollback link (doc/link-rollback.md), which starts the
    # master's transfers on a time grid: another game's protocol through it.
    set(_dump "${CMAKE_CURRENT_BINARY_DIR}/advancewars-versus-rollback")
    file(MAKE_DIRECTORY "${_dump}")
    add_test(NAME link.advancewars.versus.rollback
             COMMAND emerald_link_runner --mode rollback
                 --rom "${TEST_ADVANCE_WARS_ROM}" --no-rtc
                 --sav0 "${_advancewars_dir}/advancewars_p0.sav"
                 --sav1 "${_advancewars_dir}/advancewars_p1.sav"
                 --script0 "${_advancewars_dir}/advancewars_versus_p0.script"
                 --script1 "${_advancewars_dir}/advancewars_versus_p1.script"
                 --dump "${_dump}"
                 --speed 0 --timeout 2000)
    set_tests_properties(link.advancewars.versus.rollback PROPERTIES
        LABELS "link;advancewars;rollback" TIMEOUT 600)
    # Single-Pak: player 1 has no cartridge, and its BIOS takes the game from
    # player 0's over the cable, which then sends the rest in normal mode.
    foreach(_mode ipc socket rollback)
        set(_dump "${CMAKE_CURRENT_BINARY_DIR}/advancewars-singlepak-${_mode}")
        file(MAKE_DIRECTORY "${_dump}")
        add_test(NAME link.advancewars.singlepak.${_mode}
                 COMMAND emerald_link_runner --mode ${_mode}
                     --rom "${TEST_ADVANCE_WARS_ROM}" --no-rtc --no-cartridge
                     --sav0 "${_advancewars_dir}/advancewars_p0.sav"
                     --sav1 none
                     --script0 "${CMAKE_CURRENT_SOURCE_DIR}/advancewars_singlepak_p0.script"
                     --script1 "${CMAKE_CURRENT_SOURCE_DIR}/advancewars_singlepak_p1.script"
                     --dump "${_dump}"
                     --speed 0 --timeout 2000)
        set_tests_properties(link.advancewars.singlepak.${_mode} PROPERTIES
            LABELS "link;advancewars" TIMEOUT 600)
    endforeach()
    message(STATUS "vbam-core test: link.advancewars.* enabled")
elseif(TARGET emerald_link_runner)
    foreach(_mode ipc socket)
        add_test(NAME link.advancewars.versus.${_mode}
                 COMMAND emerald_link_runner --mode ${_mode}
                     --replay "${CMAKE_CURRENT_SOURCE_DIR}/advancewars_versus"
                     --speed 0 --timeout 2000)
        set_tests_properties(link.advancewars.versus.${_mode} PROPERTIES
            LABELS "link;advancewars" TIMEOUT 300)
    endforeach()
endif()
if(TARGET emerald_link_runner)
    add_test(NAME link.advancewars.versus.socket.latency
             COMMAND emerald_link_runner --mode socket
                 --replay "${CMAKE_CURRENT_SOURCE_DIR}/advancewars_versus"
                 --session-transfers 400 --latency-ms 50
                 --speed 0 --timeout 2000)
    add_test(NAME link.advancewars.versus.socket.internet
             COMMAND emerald_link_runner --mode socket
                 --replay "${CMAKE_CURRENT_SOURCE_DIR}/advancewars_versus"
                 --session-transfers 400
                 --net ${VBAM_LINK_TEST_NET_INTERNET}
                 --speed 0 --timeout 2000)
    set_tests_properties(link.advancewars.versus.socket.latency
        link.advancewars.versus.socket.internet
        PROPERTIES LABELS "link;advancewars" TIMEOUT 300)
endif()
# Final Fantasy Tactics Advance two-process item trade over the cable
# (link.ffta.trade.{ipc,socket}): both games load their fixture save
# (ffta_p{0,1}.sav), take Link > Trade Items at the pub until they find
# each other, and trade player 0's Wizard Hat for player 1's Chain Plate;
# each side checks that it holds the other's item and paid the 5000 gil fee
# (ffta-fixtures.md). Played for real it needs the commercial ROM: set
# TEST_FFTA_ROM to a US Final Fantasy Tactics Advance (AFXE). Without it
# the same tests replay the recording of that session
# (ffta_trade_p{0,1}.linktrace.gz). link.ffta.trade.socket.latency and
# .internet replay its first 400 transfers (of ~25400) over a link 50 ms
# each way and over the simulated Internet link: each costs a round trip.
#
# With the ROM, link.ffta.battle.{ipc,socket,buttons} play a link battle
# from the same saves: player 0 picks the mission Newbie Hunt at Team Up,
# player 1 joins it, each clan's two units take their first turns, and the
# two games must then hold the same battle, compared between them
# (ffta_battle_p{0,1}.script). It has no recording: its ~186000 transfers
# would make one of 2 MB.
#
#   TEST_FFTA_ROM     — path to the Final Fantasy Tactics Advance ROM
#   TEST_FFTA_SCRIPTS — directory with the scripts and saves
#                       (default: this directory)
set(_ffta_dir "${TEST_FFTA_SCRIPTS}")
if(NOT _ffta_dir)
    set(_ffta_dir "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
if(TARGET emerald_link_runner
        AND TEST_FFTA_ROM AND EXISTS "${TEST_FFTA_ROM}"
        AND EXISTS "${_ffta_dir}/ffta_trade_p0.script")
    foreach(_mode ${_rom_link_modes})
        vbam_link_mode_arg(_mode_args ${_mode})
        set(_dump "${CMAKE_CURRENT_BINARY_DIR}/ffta-trade-${_mode}")
        file(MAKE_DIRECTORY "${_dump}")
        add_test(NAME link.ffta.trade.${_mode}
                 COMMAND emerald_link_runner --mode ${_mode} ${_mode_args} --link cable
                     --rom "${TEST_FFTA_ROM}" --no-rtc
                     --sav0 "${_ffta_dir}/ffta_p0.sav"
                     --sav1 "${_ffta_dir}/ffta_p1.sav"
                     --script0 "${_ffta_dir}/ffta_trade_p0.script"
                     --script1 "${_ffta_dir}/ffta_trade_p1.script"
                     --dump "${_dump}"
                     --speed 0 --timeout 2000)
        set_tests_properties(link.ffta.trade.${_mode} PROPERTIES
            LABELS "link;ffta" TIMEOUT 600)
        set(_dump "${CMAKE_CURRENT_BINARY_DIR}/ffta-battle-${_mode}")
        file(MAKE_DIRECTORY "${_dump}")
        add_test(NAME link.ffta.battle.${_mode}
                 COMMAND emerald_link_runner --mode ${_mode} ${_mode_args} --link cable
                     --rom "${TEST_FFTA_ROM}" --no-rtc
                     --sav0 "${_ffta_dir}/ffta_p0.sav"
                     --sav1 "${_ffta_dir}/ffta_p1.sav"
                     --script0 "${_ffta_dir}/ffta_battle_p0.script"
                     --script1 "${_ffta_dir}/ffta_battle_p1.script"
                     --dump "${_dump}"
                     --speed 0 --timeout 2000)
        set_tests_properties(link.ffta.battle.${_mode} PROPERTIES
            LABELS "link;ffta" TIMEOUT 600)
    endforeach()
    # The trade and the battle over the rollback link. The battle has the
    # games set their link up again mid-battle with the cable's lines as
    # pins (General-Purpose mode), which the rollback link carries too.
    set(_dump "${CMAKE_CURRENT_BINARY_DIR}/ffta-trade-rollback")
    file(MAKE_DIRECTORY "${_dump}")
    add_test(NAME link.ffta.trade.rollback
             COMMAND emerald_link_runner --mode rollback --link cable
                 --rom "${TEST_FFTA_ROM}" --no-rtc
                 --sav0 "${_ffta_dir}/ffta_p0.sav"
                 --sav1 "${_ffta_dir}/ffta_p1.sav"
                 --script0 "${_ffta_dir}/ffta_trade_p0.script"
                 --script1 "${_ffta_dir}/ffta_trade_p1.script"
                 --dump "${_dump}"
                 --speed 0 --timeout 2000)
    set(_dump "${CMAKE_CURRENT_BINARY_DIR}/ffta-battle-rollback")
    file(MAKE_DIRECTORY "${_dump}")
    add_test(NAME link.ffta.battle.rollback
             COMMAND emerald_link_runner --mode rollback --link cable
                 --rom "${TEST_FFTA_ROM}" --no-rtc
                 --sav0 "${_ffta_dir}/ffta_p0.sav"
                 --sav1 "${_ffta_dir}/ffta_p1.sav"
                 --script0 "${_ffta_dir}/ffta_battle_p0.script"
                 --script1 "${_ffta_dir}/ffta_battle_p1.script"
                 --dump "${_dump}"
                 --speed 0 --timeout 2000)
    set_tests_properties(link.ffta.trade.rollback link.ffta.battle.rollback
        PROPERTIES LABELS "link;ffta;rollback" TIMEOUT 600)
    message(STATUS "vbam-core test: link.ffta.* enabled")
elseif(TARGET emerald_link_runner)
    foreach(_mode ipc socket)
        add_test(NAME link.ffta.trade.${_mode}
                 COMMAND emerald_link_runner --mode ${_mode}
                     --replay "${CMAKE_CURRENT_SOURCE_DIR}/ffta_trade"
                     --speed 0 --timeout 2000)
        set_tests_properties(link.ffta.trade.${_mode} PROPERTIES
            LABELS "link;ffta" TIMEOUT 300)
    endforeach()
endif()
if(TARGET emerald_link_runner)
    add_test(NAME link.ffta.trade.socket.latency
             COMMAND emerald_link_runner --mode socket
                 --replay "${CMAKE_CURRENT_SOURCE_DIR}/ffta_trade"
                 --session-transfers 400 --latency-ms 50
                 --speed 0 --timeout 2000)
    add_test(NAME link.ffta.trade.socket.internet
             COMMAND emerald_link_runner --mode socket
                 --replay "${CMAKE_CURRENT_SOURCE_DIR}/ffta_trade"
                 --session-transfers 400
                 --net ${VBAM_LINK_TEST_NET_INTERNET}
                 --speed 0 --timeout 2000)
    set_tests_properties(link.ffta.trade.socket.latency
        link.ffta.trade.socket.internet
        PROPERTIES LABELS "link;ffta" TIMEOUT 300)
endif()
# Pokémon Crystal two-process Game Boy link sessions over the Game Boy
# link (link.crystal.{trade,battle}.{ipc,socket}), with gb_link_runner, the
# Game Boy counterpart of emerald_link_runner. Played for real they need the
# commercial ROM, which cannot be bundled: set TEST_CRYSTAL_ROM to a US
# Pokémon Crystal 1.1. Without it the same tests replay vendored recordings
# of the sessions (crystal_{trade,battle}_p{0,1}.linktrace.gz) through the
# link, no ROM involved; link.crystal.{trade,battle}.socket.latency replays
# them over a socket link 50 ms each way. The saves, scripts and recordings
# are described in crystal-fixtures.md.
#
#   TEST_CRYSTAL_ROM      — path to the Crystal ROM (required)
#   TEST_CRYSTAL_SAV0/1   — per-player battery saves (default:
#                                crystal_cyndaquil.sav, crystal_totodile.sav)
#   TEST_CRYSTAL_SCRIPTS  — directory containing the
#                                crystal_{trade,battle}_p{0,1}.script
#                                (default: this directory)
if(ENABLE_LINK AND (UNIX OR WIN32) AND NOT ANDROID AND NOT CMAKE_CROSSCOMPILING)
    add_executable(gb_link_runner gb_link_runner.cpp)
    target_link_libraries(gb_link_runner PRIVATE vbam-core Threads::Threads)
    if(APPLE)
        if(NOT LIBICONV_LIB)
            find_library(LIBICONV_LIB NAMES libiconv iconv)
        endif()
        target_link_libraries(gb_link_runner PRIVATE
            "-framework CoreFoundation" ${LIBICONV_LIB})
    endif()

    set(_crystal_sav0 "${TEST_CRYSTAL_SAV0}")
    if(NOT _crystal_sav0)
        set(_crystal_sav0 "${CMAKE_CURRENT_SOURCE_DIR}/crystal_cyndaquil.sav")
    endif()
    set(_crystal_sav1 "${TEST_CRYSTAL_SAV1}")
    if(NOT _crystal_sav1)
        set(_crystal_sav1 "${CMAKE_CURRENT_SOURCE_DIR}/crystal_totodile.sav")
    endif()
    set(_crystal_scripts "${TEST_CRYSTAL_SCRIPTS}")
    if(NOT _crystal_scripts)
        set(_crystal_scripts "${CMAKE_CURRENT_SOURCE_DIR}")
    endif()

    if(TEST_CRYSTAL_ROM AND EXISTS "${TEST_CRYSTAL_ROM}"
            AND EXISTS "${_crystal_sav0}" AND EXISTS "${_crystal_sav1}"
            AND EXISTS "${_crystal_scripts}/crystal_club.script")
        foreach(_scenario trade battle)
            foreach(_mode ${_rom_link_modes})
                vbam_link_mode_arg(_mode_args ${_mode})
                set(_dump "${CMAKE_CURRENT_BINARY_DIR}/crystal-${_scenario}-${_mode}")
                file(MAKE_DIRECTORY "${_dump}")
                # Paced at 3x real time (the runner's default): the Game
                # Boy link has no clock of its own to keep the two games in
                # step, the wall clock does it, as for two GUI instances.
                add_test(NAME link.crystal.${_scenario}.${_mode}
                         COMMAND gb_link_runner --mode ${_mode} ${_mode_args}
                             --rom "${TEST_CRYSTAL_ROM}"
                             --sav0 "${_crystal_sav0}"
                             --sav1 "${_crystal_sav1}"
                             --script0 "${_crystal_scripts}/crystal_${_scenario}_p0.script"
                             --script1 "${_crystal_scripts}/crystal_${_scenario}_p1.script"
                             --dump "${_dump}"
                             --speed 3 --timeout 2000)
                set_tests_properties(link.crystal.${_scenario}.${_mode} PROPERTIES
                    LABELS "link;crystal" TIMEOUT 600)
            endforeach()
        endforeach()
        foreach(_scenario trade battle)
            vbam_link_rollback_tests(link.crystal.${_scenario}.rollback crystal
                gb_link_runner
                    --rom "${TEST_CRYSTAL_ROM}"
                    --sav0 "${_crystal_sav0}"
                    --sav1 "${_crystal_sav1}"
                    --script0 "${_crystal_scripts}/crystal_${_scenario}_p0.script"
                    --script1 "${_crystal_scripts}/crystal_${_scenario}_p1.script")
        endforeach()
        message(STATUS "vbam-core test: link.crystal.* enabled")
    else()
        foreach(_scenario trade battle)
            foreach(_mode ipc socket)
                add_test(NAME link.crystal.${_scenario}.${_mode}
                         COMMAND gb_link_runner --mode ${_mode}
                             --replay "${CMAKE_CURRENT_SOURCE_DIR}/crystal_${_scenario}"
                             --speed 0 --timeout 2000)
                set_tests_properties(link.crystal.${_scenario}.${_mode} PROPERTIES
                    LABELS "link;crystal" TIMEOUT 300)
            endforeach()
        endforeach()
        message(VERBOSE "vbam-core test: link.crystal.* replay recordings; set "
            "TEST_CRYSTAL_ROM to play them")
    endif()
    foreach(_scenario trade battle)
        add_test(NAME link.crystal.${_scenario}.socket.latency
                 COMMAND gb_link_runner --mode socket
                     --replay "${CMAKE_CURRENT_SOURCE_DIR}/crystal_${_scenario}"
                     --session-bytes 20 --latency-ms 50
                     --speed 0 --timeout 2000)
        add_test(NAME link.crystal.${_scenario}.socket.internet
                 COMMAND gb_link_runner --mode socket
                     --replay "${CMAKE_CURRENT_SOURCE_DIR}/crystal_${_scenario}"
                     --session-bytes 20
                     --net ${VBAM_LINK_TEST_NET_INTERNET}
                     --speed 0 --timeout 2000)
        set_tests_properties(link.crystal.${_scenario}.socket.latency
            link.crystal.${_scenario}.socket.internet
            PROPERTIES LABELS "link;crystal" TIMEOUT 300)
    endforeach()
endif()
# The rollback link's connection breaks 3 s in: it starts over by itself.
if(TARGET emerald_link_runner)
    set(_dump "${CMAKE_CURRENT_BINARY_DIR}/rollback-reconnect")
    file(MAKE_DIRECTORY "${_dump}")
    add_test(NAME link.rollback.reconnect
             COMMAND emerald_link_runner --mode rollback --link cable
                 --net "up=10,down=10,cut=3000"
                 --rom "${CMAKE_CURRENT_SOURCE_DIR}/suite.gba"
                 --savetype 2 --no-rtc --sav0 none --sav1 none
                 --script0 "${CMAKE_CURRENT_SOURCE_DIR}/link_rollback_relink.script"
                 --script1 "${CMAKE_CURRENT_SOURCE_DIR}/link_rollback_relink.script"
                 --dump "${_dump}" --speed 1 --timeout 2000)
    # Paced as the frontends pace it, by the sound, on clocks that differ.
    set(_dump "${CMAKE_CURRENT_BINARY_DIR}/rollback-drift")
    file(MAKE_DIRECTORY "${_dump}")
    add_test(NAME link.rollback.drift
             COMMAND emerald_link_runner --mode rollback --link cable
                 --latency-ms 10 --sound-paced
                 --rom "${CMAKE_CURRENT_SOURCE_DIR}/suite.gba"
                 --savetype 2 --no-rtc --sav0 none --sav1 none
                 --script0 "${CMAKE_CURRENT_SOURCE_DIR}/link_rollback_drift_p0.script"
                 --script1 "${CMAKE_CURRENT_SOURCE_DIR}/link_rollback_drift_p1.script"
                 --dump "${_dump}" --speed 1 --timeout 2000)
    # Bytes that are no message among them (VBAM_LINK_TEST_JUNK).
    set(_dump "${CMAKE_CURRENT_BINARY_DIR}/rollback-junk")
    file(MAKE_DIRECTORY "${_dump}")
    add_test(NAME link.rollback.junk
             COMMAND emerald_link_runner --mode rollback --link cable
                 --latency-ms 10
                 --rom "${CMAKE_CURRENT_SOURCE_DIR}/suite.gba"
                 --savetype 2 --no-rtc --sav0 none --sav1 none
                 --script0 "${CMAKE_CURRENT_SOURCE_DIR}/link_rollback_drift_p0.script"
                 --script1 "${CMAKE_CURRENT_SOURCE_DIR}/link_rollback_drift_p1.script"
                 --dump "${_dump}" --speed 1 --timeout 2000)
    set_tests_properties(link.rollback.junk PROPERTIES
        LABELS "link;rollback" TIMEOUT 120 ENVIRONMENT "VBAM_LINK_TEST_JUNK=3")
    # One player pauses: the other waits, and does not run on without them.
    set(_dump "${CMAKE_CURRENT_BINARY_DIR}/rollback-pause")
    file(MAKE_DIRECTORY "${_dump}")
    add_test(NAME link.rollback.pause
             COMMAND emerald_link_runner --mode rollback --link cable
                 --latency-ms 10
                 --rom "${CMAKE_CURRENT_SOURCE_DIR}/suite.gba"
                 --savetype 2 --no-rtc --sav0 none --sav1 none
                 --script0 "${CMAKE_CURRENT_SOURCE_DIR}/link_rollback_pause_p0.script"
                 --script1 "${CMAKE_CURRENT_SOURCE_DIR}/link_rollback_pause_p1.script"
                 --dump "${_dump}" --speed 1 --timeout 2000)
    set_tests_properties(link.rollback.reconnect link.rollback.drift link.rollback.pause PROPERTIES
        LABELS "link;rollback" TIMEOUT 120)
endif()

# The games run at full speed over 30 ms each way (link.fps.<game>.<mode>):
# their sessions above at real time, over the rollback link (the cables, the
# wireless adapter), must average 57 frames a second of the console's 59.7,
# for both players; and in button press mode, both players' games on the
# server, the client must be shown as many different pictures a second. Not
# over the network link without rollback, which waits a round trip for a
# byte. They need the ROMs, and a machine that is not busy with something
# else.
function(vbam_link_fps_test name runner rom sav0 sav1 script0 script1)
    set(_dump "${CMAKE_CURRENT_BINARY_DIR}/fps-${name}")
    file(MAKE_DIRECTORY "${_dump}")
    add_test(NAME link.fps.${name}
             COMMAND ${runner} --rom "${rom}" --sav0 "${sav0}" --sav1 "${sav1}"
                 --script0 "${script0}" --script1 "${script1}"
                 --dump "${_dump}" --latency-ms 30 --speed 1
                 --timeout 2000 ${ARGN})
    set_tests_properties(link.fps.${name} PROPERTIES
        LABELS "link;fps" TIMEOUT 900)
endfunction()
set(_fps_played --mode rollback --link cable --min-avg-fps 57)
set(_fps_buttons --mode buttons --live)
set(_fps_scripts "${CMAKE_CURRENT_SOURCE_DIR}/link_fps_buttons_p0.script"
    "${CMAKE_CURRENT_SOURCE_DIR}/link_fps_buttons_p1.script")
if(TEST link.emerald.trade.rollback)
    foreach(_scenario trade battle)
        vbam_link_fps_test(emerald.${_scenario}.rollback emerald_link_runner
            "${TEST_EMERALD_ROM}" "${_emerald_sav0}" "${_emerald_sav1}"
            "${_emerald_scripts}/emerald_${_scenario}_p0.script"
            "${_emerald_scripts}/emerald_${_scenario}_p1.script" ${_fps_played})
        vbam_link_fps_test(emerald.${_scenario}.rfu.rollback emerald_link_runner
            "${TEST_EMERALD_ROM}" "${_emerald_sav0}" "${_emerald_sav1}"
            "${_emerald_scripts}/emerald_rfu_${_scenario}_p0.script"
            "${_emerald_scripts}/emerald_rfu_${_scenario}_p1.script"
            --mode rollback --link rfu --min-avg-fps 57)
    endforeach()
    vbam_link_fps_test(emerald.buttons emerald_link_runner
        "${TEST_EMERALD_ROM}" "${_emerald_sav0}" "${_emerald_sav1}"
        ${_fps_scripts} ${_fps_buttons} --link cable)
endif()
if(TEST link.advancewars.versus.rollback)
    vbam_link_fps_test(advancewars.rollback emerald_link_runner
        "${TEST_ADVANCE_WARS_ROM}" "${_advancewars_dir}/advancewars_p0.sav"
        "${_advancewars_dir}/advancewars_p1.sav"
        "${_advancewars_dir}/advancewars_versus_p0.script"
        "${_advancewars_dir}/advancewars_versus_p1.script" ${_fps_played} --no-rtc)
    vbam_link_fps_test(advancewars.buttons emerald_link_runner
        "${TEST_ADVANCE_WARS_ROM}" "${_advancewars_dir}/advancewars_p0.sav"
        "${_advancewars_dir}/advancewars_p1.sav"
        ${_fps_scripts} ${_fps_buttons} --link cable --no-rtc)
    # The download to a player without a cartridge as well, and the battle.
    vbam_link_fps_test(advancewars.singlepak.rollback emerald_link_runner
        "${TEST_ADVANCE_WARS_ROM}" "${_advancewars_dir}/advancewars_p0.sav" none
        "${CMAKE_CURRENT_SOURCE_DIR}/advancewars_singlepak_p0.script"
        "${CMAKE_CURRENT_SOURCE_DIR}/advancewars_singlepak_p1.script"
        ${_fps_played} --no-rtc --no-cartridge)
endif()
if(TEST link.ffta.trade.rollback)
    foreach(_scenario trade battle)
        vbam_link_fps_test(ffta.${_scenario}.rollback emerald_link_runner
            "${TEST_FFTA_ROM}" "${_ffta_dir}/ffta_p0.sav" "${_ffta_dir}/ffta_p1.sav"
            "${_ffta_dir}/ffta_${_scenario}_p0.script"
            "${_ffta_dir}/ffta_${_scenario}_p1.script" ${_fps_played} --no-rtc)
    endforeach()
    vbam_link_fps_test(ffta.buttons emerald_link_runner
        "${TEST_FFTA_ROM}" "${_ffta_dir}/ffta_p0.sav" "${_ffta_dir}/ffta_p1.sav"
        ${_fps_scripts} ${_fps_buttons} --link cable --no-rtc)
endif()
if(TEST link.crystal.trade.rollback)
    foreach(_scenario trade battle)
        vbam_link_fps_test(crystal.${_scenario}.rollback gb_link_runner
            "${TEST_CRYSTAL_ROM}" "${_crystal_sav0}" "${_crystal_sav1}"
            "${_crystal_scripts}/crystal_${_scenario}_p0.script"
            "${_crystal_scripts}/crystal_${_scenario}_p1.script"
            --mode rollback --min-avg-fps 57)
    endforeach()
endif()
if(TEST link.crystal.trade.buttons)
    vbam_link_fps_test(crystal.buttons gb_link_runner
        "${TEST_CRYSTAL_ROM}" "${_crystal_sav0}" "${_crystal_sav1}"
        ${_fps_scripts} ${_fps_buttons})
endif()

# Three and four Game Boys on a Four Player Adapter (gbFourPlayer.h), over the
# rollback link and in button press mode: link.gb4.<mode>.players<n>, with a
# small game of the tests' own (gb_four_player.asm), and link.f1race.<mode>,
# F-1 Race's four player race, with that ROM, which cannot be bundled: set
# TEST_F1RACE_ROM. In the end each game must have the rank it had when the
# scripts were written, the same race in both modes, and over the rollback
# link all must have been sent the same in every frame (--agree).
if(TARGET gb_link_runner)
    function(vbam_link_gb4_test name label)
        set(_dump "${CMAKE_CURRENT_BINARY_DIR}/${name}")
        file(MAKE_DIRECTORY "${_dump}")
        add_test(NAME ${name}
                 COMMAND gb_link_runner --sav0 none --sav1 none
                     --dump "${_dump}" --timeout 2000 ${ARGN})
        set_tests_properties(${name} PROPERTIES LABELS "${label}" TIMEOUT 300)
    endfunction()

    set(_gb4 --rom "${CMAKE_CURRENT_SOURCE_DIR}/gb_four_player.gb")
    set(_f1race --rom "${TEST_F1RACE_ROM}" --players 4)
    foreach(_p 0 1 2 3)
        list(APPEND _gb4
            --script${_p} "${CMAKE_CURRENT_SOURCE_DIR}/gb_four_player_p${_p}.script")
        list(APPEND _f1race
            --script${_p} "${CMAKE_CURRENT_SOURCE_DIR}/f1race_p${_p}.script")
    endforeach()
    # That game sends something new in every packet, which cannot be guessed:
    # over latency it is slow, and .latency only checks that it is right.
    set(_gb4_rollback ${_gb4} --mode rollback --agree c010 16)
    foreach(_n 3 4)
        vbam_link_gb4_test(link.gb4.rollback.players${_n} "link;rollback"
            ${_gb4_rollback} --players ${_n} --speed 3)
        vbam_link_gb4_test(link.gb4.buttons.players${_n} "link"
            ${_gb4} --mode buttons --players ${_n} --speed 3)
    endforeach()
    vbam_link_gb4_test(link.gb4.rollback.latency "link;rollback"
        ${_gb4_rollback} --players 4 --speed 1 --latency-ms 40)
    vbam_link_gb4_test(link.gb4.rollback.check "link;rollback"
        ${_gb4_rollback} --players 4 --speed 3)
    set_tests_properties(link.gb4.rollback.check PROPERTIES
        ENVIRONMENT "VBAM_ROLLBACK_CHECK=2")
    vbam_link_gb4_test(link.gb4.buttons.latency "link"
        ${_gb4} --mode buttons --players 4 --speed 3 --latency-ms 10)

    set(_gb4 --rom "${CMAKE_CURRENT_SOURCE_DIR}/gb_four_player.gb" --players 4)
    vbam_link_gb4_test(link.gb4.rollback.reconnect "link;rollback"
        ${_gb4} --mode rollback --speed 1 --net "up=10,down=10,cut=3000"
        --script0 "${CMAKE_CURRENT_SOURCE_DIR}/gb_four_player_relink.script"
        --script1 "${CMAKE_CURRENT_SOURCE_DIR}/gb_four_player_relink.script")
    vbam_link_gb4_test(link.gb4.buttons.reconnect "link"
        ${_gb4} --mode buttons --speed 3
        --script0 "${CMAKE_CURRENT_SOURCE_DIR}/gb_four_player_drop_p0.script"
        --script1 "${CMAKE_CURRENT_SOURCE_DIR}/gb_four_player_drop_p1.script")
    vbam_link_gb4_test(link.gb4.buttons.leave "link"
        ${_gb4} --mode buttons --speed 0 --net "up=40,down=40,jitter=40"
        --script0 "${CMAKE_CURRENT_SOURCE_DIR}/gb_four_player_leave.script"
        --script1 "${CMAKE_CURRENT_SOURCE_DIR}/gb_four_player_leave.script")

    if(TEST_F1RACE_ROM AND EXISTS "${TEST_F1RACE_ROM}")
        set(_f1race_rollback ${_f1race} --mode rollback --agree cd01 16)
        vbam_link_gb4_test(link.f1race.rollback "link;f1race;rollback"
            ${_f1race_rollback} --speed 3)
        vbam_link_gb4_test(link.f1race.rollback.latency "link;f1race;rollback"
            ${_f1race_rollback} --speed 1 --latency-ms 40 --min-avg-fps 55)
        vbam_link_gb4_test(link.f1race.rollback.check "link;f1race;rollback"
            ${_f1race_rollback} --speed 3)
        set_tests_properties(link.f1race.rollback.check PROPERTIES
            ENVIRONMENT "VBAM_ROLLBACK_CHECK=2")
        vbam_link_gb4_test(link.f1race.buttons "link;f1race"
            ${_f1race} --mode buttons --speed 3)
        # As link.fps.* above.
        vbam_link_gb4_test(link.fps.f1race.rollback "link;fps"
            ${_f1race_rollback} --speed 1 --latency-ms 30 --min-avg-fps 57)
        set(_f1race --rom "${TEST_F1RACE_ROM}" --players 4)
        foreach(_p 0 1)
            list(APPEND _f1race
                --script${_p} "${CMAKE_CURRENT_SOURCE_DIR}/link_fps_buttons_p${_p}.script")
        endforeach()
        vbam_link_gb4_test(link.fps.f1race.buttons "link;fps"
            ${_f1race} ${_fps_buttons} --speed 1 --latency-ms 30)
    endif()
endif()

# Button press mode over the Game Boy link, with a Mooneye ROM, which ships
# with the tests (see link.buttons.gba).
if(TARGET gb_link_runner)
    set(_dump "${CMAKE_CURRENT_BINARY_DIR}/buttons-gb")
    file(MAKE_DIRECTORY "${_dump}")
    add_test(NAME link.buttons.gb
             COMMAND gb_link_runner --mode buttons
                 --rom "${CMAKE_CURRENT_SOURCE_DIR}/mooneye/acceptance/add_sp_e_timing.gb"
                 --sav0 none --sav1 none
                 --script0 "${CMAKE_CURRENT_SOURCE_DIR}/link_buttons_gb.script"
                 --script1 "${CMAKE_CURRENT_SOURCE_DIR}/link_buttons_gb.script"
                 --dump "${_dump}" --speed 0 --timeout 2000)
    set_tests_properties(link.buttons.gb PROPERTIES LABELS "link" TIMEOUT 300)

    # Player 1's battery save goes to the server and comes back.
    string(REPEAT "VBAMSAVE" 1024 _save)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/link_buttons_gb.sav" "${_save}")
    set(_dump "${CMAKE_CURRENT_BINARY_DIR}/buttons-gb-save")
    file(MAKE_DIRECTORY "${_dump}")
    add_test(NAME link.buttons.gb.save
             COMMAND gb_link_runner --mode buttons
                 --rom "${CMAKE_CURRENT_SOURCE_DIR}/mooneye/acceptance/oam_dma/sources-GS.gb"
                 --sav0 none --sav1 "${CMAKE_CURRENT_BINARY_DIR}/link_buttons_gb.sav"
                 --script0 "${CMAKE_CURRENT_SOURCE_DIR}/link_buttons_gb.script"
                 --script1 "${CMAKE_CURRENT_SOURCE_DIR}/link_buttons_gb_save.script"
                 --dump "${_dump}" --speed 0 --timeout 2000)
    set_tests_properties(link.buttons.gb.save PROPERTIES LABELS "link" TIMEOUT 300)
endif()
