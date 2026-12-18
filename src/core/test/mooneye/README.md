# Mooneye Test Suite acceptance ROMs

The `acceptance/` tree here is the prebuilt acceptance set of Joonas
Javanainen's (gekkio) Mooneye Test Suite, unmodified: the 75 `.gb` files of
the release, without the `.sym` debug symbols that come with them.

- Version: `mts-20240926-1737-443f6e1` (upstream commit `443f6e1`)
- Source: https://github.com/Gekkio/mooneye-test-suite
- Archive: https://gekkio.fi/files/mooneye-test-suite/mts-20240926-1737-443f6e1/mts-20240926-1737-443f6e1.tar.xz
- Archive SHA-256: `d9ab11a01351e0eb2dea485237027c4dd66c0528c707d21ff78604157b967837`
- License: MIT, see `LICENSE` (copied from the archive)

`gb.mooneye` runs `gb_suite_runner` over this directory by default
(`TEST_GB_MTS_ROMS` points it at another copy) in builds with
`ENABLE_LINK` (the ROMs report through the serial port, which is compiled
out without it), and
`gb.mooneye.link.ipc` and `gb.mooneye.link.socket` run it again with a
Game Boy link up to a second emulator process. The runner recognizes
the ROMs as Mooneye tests by the `mooneye` in their path, so keep that in
the directory name.

Each test reports through the serial port: Fibonacci bytes
`3 5 8 13 21 34` for a pass, six `0x42` for a failure.

To update, download a newer release from the page above, replace
`acceptance/` with its `acceptance/*.gb` files, update `LICENSE` and the
version, URL and checksum here, and set `TEST_GB_MTS_MIN_PASS` in
`src/core/test/CMakeLists.txt` to the new pass count.
