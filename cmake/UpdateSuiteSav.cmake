# Build-time companion to GbaSuiteRom.cmake, invoked via `cmake -P` as a
# POST_BUILD step on suite_runner when UPDATE_SUITE_ROM is on. Runs the
# freshly built runner over the freshly built suite.gba once (HLE BIOS, no
# pass floor: the point is only to make the ROM write its SRAM), then
# copies the resulting SRAM image over the vendored suite.sav.
#
# Inputs (passed with -D):
#   RUNNER         path to the suite_runner binary just built
#   FRESH_ROM      the freshly built suite.gba (build tree)
#   BUILD_DIR      src/core/test build directory (where the runner writes
#                  the build-tree suite.sav next to the ROM copy)
#   VENDORED_DIR   src/core/test source directory (suite.sav lands here)
cmake_minimum_required(VERSION 3.19)

# The runner derives its save-file name from the ROM path and writes it
# next to the ROM; run it from BUILD_DIR against the build-tree copy so
# the SRAM lands there too.
set(_rom_copy "${BUILD_DIR}/suite.gba")
if(NOT EXISTS "${_rom_copy}")
    configure_file("${FRESH_ROM}" "${_rom_copy}" COPYONLY)
endif()

execute_process(
    COMMAND "${RUNNER}" "--hle" "${_rom_copy}"
    WORKING_DIRECTORY "${BUILD_DIR}"
    RESULT_VARIABLE _rc
    OUTPUT_QUIET ERROR_QUIET)
# The run is expected to end below the pass floor or with suite-level
# failures while the ROM is mid-update; a nonzero exit is fine as long as
# the SRAM image was produced. Only a missing suite.sav is fatal.

set(_sav "${BUILD_DIR}/suite.sav")
if(NOT EXISTS "${_sav}")
    message(WARNING "UPDATE_SUITE_ROM: suite_runner produced no suite.sav; "
        "the vendored suite.sav was left untouched")
    return()
endif()

file(COPY "${_sav}" DESTINATION "${VENDORED_DIR}")
message(STATUS "UPDATE_SUITE_ROM: regenerated suite.sav from the fresh ROM "
    "and copied it over ${VENDORED_DIR}/suite.sav")