# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

VisualBoyAdvance-M (VBA-M) is a Game Boy and Game Boy Advance emulator written in C++ with multiple frontends. The project has evolved from the original VisualBoyAdvance emulator with enhanced features and cross-platform support.

## Build System

This project uses CMake as the primary build system. The libretro core has a separate Makefile-based build.

### Standard Build Commands

```bash
# Configure and build (Release)
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release -G Ninja
ninja

# Configure and build (Debug)
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Debug -G Ninja
ninja

# Install dependencies (Linux/macOS/MSYS2)
./installdeps

# Run tests
cd build
ctest -j --output-on-failure

# Build libretro core
cd src/libretro
make -j$(nproc)
```

### Important CMake Options

- `ENABLE_SDL`: Build the SDL port (default: ON on Linux/BSD, OFF elsewhere)
- `ENABLE_WX`: Build the wxWidgets port (default: ON)
- `ENABLE_QT`: Build the Qt 6 port (default: OFF; needs Qt6 Core/Gui/Widgets/OpenGL/OpenGLWidgets/Network/PrintSupport)
- `ENABLE_DEBUGGER`: Enable the debugger (default: ON; OFF on Android, Retro68)
- `ENABLE_LINK`: Enable GBA linking functionality (default: ON; OFF on Android).
  The link's state is per link (`class Link` in `gbaLink.cpp`); the
  `gbaLink.h` functions act on the calling thread's (`LinkScope`, else the
  process's). In the network link's button press mode
  (`core/gba/linkButtons.h`, the link dialogs' Mode choice, INI
  `GBA/LinkButtons*`) the server runs the games of players 2 to 4 (by
  default the ROM loaded on the server), each in a thread with its own
  emulator and link, linked over IPC
  (`Emulator::emuRawPicture`/`emuSampleRate`, `EmulatorHostScope`),
  and a client sends its battery save and buttons, shows the frames and
  gets the save back (`doc/link-protocol.md`); not on Retro68. In rollback
  mode (the dialogs' "Rollback", INI `GBA/LinkRollback`,
  `doc/link-rollback.md`) each game runs on guesses
  (`internal/linkGuess.h`) and goes back when one was wrong:
  `core/gba/linkRollback.cpp`, and a class for each of the GBA cable
  (`linkRollbackCable`), the Game Boy cable (`linkRollbackGB`), the Four
  Player Adapter that three or four Game Boys are on, in these two modes only
  (`linkRollbackGB4`, `internal/gbFourPlayer.h`), and the Wireless Adapter
  (`linkRollbackRfu`). The GameCube link (Dolphin's JOY bus,
  `internal/gbaSockClient.*`) can start with no ROM ("Start without a game",
  INI `GBA/LinkNoCartridge`, `GBA::CPULoadNoCartridge()`): the BIOS file, or
  the built-in BIOS's own receiver (`internal/joyBoot.s`, assembled into
  `joyBoot.h` by `tools/joyboot.py`), takes the program that the GameCube
  sends; on a cable link that BIOS takes one from the first player instead
  (Single-Pak: "Join without a game", or a local link joined with no game
  loaded), and the cable carries the normal mode (`internal/linkNormal.h`)
  that those games then send the rest in.
  The cable's receiver and the BIOS calls that call the game back or wait for the link (the
  sound driver's main call, the music player, MultiBoot) are GBA code in the
  built-in BIOS, `internal/biosCalls.c`, compiled into `biosCalls.h` by
  `tools/bioscalls.py` (clang and lld). The Windows
  in-place updater deletes the `vbam-link-host.exe` older versions used
- `ENABLE_UPNP`: UPnP for the network link on the vendored miniupnpc
  (`third_party/miniupnpc`; default: ON with `ENABLE_LINK`, OFF on Retro68;
  `VBAM_ENABLE_UPNP`): `src/core/gba/linkUpnp.*` forwards the server's TCP
  port on the router from a worker thread while it listens (a day's lease,
  renewed every 12 hours; not on loopback; INI `GBA/LinkUPnP`), and the
  Start Network Link dialogs show the
  public IP (UPnP, else `https://api.ipify.org`)
  The link's streams (`LinkStream`, `gbaLinkStream.*`) also send their
  bytes as UDP datagrams on the link's port (`LinkDatagrams`; UPnP forwards
  UDP too), each with the last sends again, and take a byte from whichever
  brings it first, so a lost packet does not stall the link for a round
  trip; TCP alone still carries a session (`doc/link-protocol.md`,
  "Datagrams"; `VBAM_LINK_DATAGRAMS=0` turns them off; not button press mode)
- `ENABLE_FFMPEG`: Enable ffmpeg A/V recording (default: AUTO)
- `ENABLE_METAL`: Build the Metal shaders on macOS (default: ON). Left at
  the default, a missing Metal compiler, or the stub xcrun finds without
  Xcode 26's separate Metal Toolchain download, only turns it off with a
  warning; set ON on the command line (the Mac nightly, in
  `tools/macOS/builder`), it stops the configure
- `ENABLE_ONLINEUPDATES`: "Check for updates" in the wx port (default: ON;
  Linux and Android have only wxSparkle, and the Android APK then asks for
  `REQUEST_INSTALL_PACKAGES`)
- `ENABLE_WXSPARKLE`: use wxSparkle for it (default: ON); OFF falls back to
  the WinSparkle DLL (Windows) / Sparkle.framework (macOS)
- `BUILD_TESTING`: Build tests and enable ctest support (default: ON)
- `ENABLE_ASAN`: Enable AddressSanitizer (GCC/Clang: Debug builds only;
  default: OFF)
- `ENABLE_GLES`: the OpenGL ES 2 renderer (default: ON on Android and ARM
  Linux): the wx port's is a QOpenGLWidget on Android and elsewhere a plain
  panel with its own EGL display, context and surface, not wx's GL canvas, so
  wx may be built with EGL or GLX (`src/wx/gles-panel.cpp`; needs OpenGL ES 2
  and EGL): an X11 child window (10-bit SDR on a depth-30 visual with deep
  color) or a Wayland subsurface with a wl_egl_window (libwayland-egl,
  `VBAM_GLES_WAYLAND_PANEL`; paced by frame callbacks; HDR through
  wp_color_manager_v1 or `EGL_EXT_gl_colorspace_bt2020_pq`, plus an ES 3 or
  `GL_EXT_texture_type_2_10_10_10_REV` 10-bit texture); the dialog's one
  "OpenGL" choice saves it where it is built; one OpenGL check
  in `cmake/Dependencies.cmake` reports desktop OpenGL, OpenGL ES 2 and EGL
  (`VBAM_OPENGL_FOUND`, `VBAM_GLES2_FOUND`, `VBAM_EGL_FOUND`; `NO_OGL`,
  `NO_OPENGL`, `HAVE_EGL`), and `vbam_find_qt6()` keeps Qt's own lookups of
  them quiet

## Architecture

### Core Structure

The codebase is organized into distinct layers:

**src/core/** - Emulator core (platform-independent)
- `gb/` - Game Boy emulator implementation
- `gba/` - Game Boy Advance emulator implementation
- `apu/` - Audio Processing Unit shared code
- `base/` - Core utilities and base classes
- `fex/` - File extraction utilities

The `vbam-core` library contains both GB and GBA emulators. These are tightly coupled through shared Link and Sound emulation code. Future refactoring may separate these into independent targets.

**src/wx/** - wxWidgets GUI frontend (primary frontend)
- Main GUI application with cross-platform support
- Platform-specific renderers (OpenGL, Metal on macOS, etc.)
- Handles configuration, input, and display
- Online updater (`ENABLE_ONLINEUPDATES`): wxSparkle, the wxWidgets port of
  WinSparkle, vendored in `third_party/wxSparkle` (from
  github.com/andyvand/wxSparkle) and linked statically on every platform,
  Retro68 included (with `ENABLE_LINK` there, libcurl gets its sockets from
  SFML's MacTCP layer instead of libmactcp -- both define the BSD socket
  API -- through `WXSPARKLE_MACTCP_TARGET=sfml-network`; the layer keeps
  libmactcp's ABI: 16-bit `sa_family`, no `sa_len`, `closesocket()`,
  `ioctlsocket()`, `gethostbyname()`, `mactcp_set_idle_func()`; the PPC code
  is over 40 MB with FFmpeg and the updater, past `bl`'s +-32 MB reach, so
  `src/wx/CMakeLists.txt` names libstdc++/libgcc/libc (full paths: `-lc`
  there takes nothing) before the FFmpeg libraries, putting the runtime
  mid-image; on PPC the sysroot's libcurl/OpenSSL, built
  without `-mminimal-toc`, overflow the 64 KB TOC by ~1.5 KB, so they must be
  rebuilt with it first). `src/wx/CMakeLists.txt` hands it the app's own
  wxWidgets as `WXSPARKLE_WX_TARGET` and turns off its install, example, tool
  and tests; it needs expat. HTTPS (`WXSPARKLE_HTTP_BACKEND`, auto): the
  first usable of wxWebRequest (wx `net`; only off the main thread while the
  main loop runs, on macOS only from 13), the OS stack (WinHTTP; NSURLSession,
  which before macOS 13 also trusts the embedded `cert.pem`) and libcurl >=
  7.77 (Linux, or as wx's fallback; the active TLS library is read from
  `curl_version_info()`, and the embedded Mozilla bundle is used where it has
  no usable system store). Windows x64/ARM64 and macOS builds have no curl;
  XP (`WINXP`) is always curl + OpenSSL with the bundle, as is Retro68;
  `WXSPARKLE_HTTP_BACKEND=wx|native|curl` in the environment forces one at
  run time. Glue in
  `src/wx/autoupdater/wxsparkle/autoupdater.cpp` (feed
  `data.visualboyadvance-m.org/appcast.xml`, company/app
  `visualboyadvance-m`/`VisualBoyAdvance-M`, so WinSparkle's registry
  settings carry over; `UPDATER_EDDSA_PUBLIC_KEY` turns on signature
  checks); `shutdownAutoupdater()` runs in `OnExit()` while wx is still up.
  `UPDATER_CHANNEL` (empty: `nightly` with `NIGHTLY_BUILD`, which the
  nightly builders pass, else `stable`) picks
  `stable` (appcast) or `nightly`: wxSparkle's directory feed
  (`win_sparkle_set_directory_feed()`, our addition) reads the autoindex at
  `nightly.visualboyadvance-m.org` for this platform's file (Windows, macOS,
  Android), its listed date (UTC) is the version and must match the file's
  Last-Modified to the minute, and it is compared with the date of the file
  this build came from (recorded when the updater installs one and a build
  with another build time then runs) or the configure-time build time plus
  `UPDATER_NIGHTLY_GRACE_HOURS` (12); nightlies are unsigned, so the
  EdDSA key is only used on stable.
  On Windows and macOS updates install in place
  (`autoupdater/wxsparkle/inplace-update*`, wxSparkle's run-installer
  callback; 0 from it falls back to opening the zip): Windows renames the
  running exe to `<exe>.old`, puts the zip's exe in its place and starts it
  with `VBAM_UPDATER_WAIT_PID` (`InPlaceUpdateStartup()` at the top of
  `OnInit()` waits for the old process, then deletes `.old`); macOS hands it
  to the unsandboxed `Contents/Helpers/vbam-updater.app`, started through
  Launch Services, which strips a sandboxed caller's arguments, so the
  request is a plist in `<home>/Library/Caches/<bundle id>/` (the container's
  when sandboxed) that the helper deletes on reading -- the app's success
  signal, since LS's completion handler waits for the helper to exit; the
  helper `ditto`s the zip beside the bundle, sets +x on `MacOS/` files and
  Mach-O files, clears quarantine, swaps with `RENAME_SWAP` and relaunches,
  or unpacks to ~/Downloads and reveals it when the location is not writable.

**src/sdl/** - SDL-based frontend (command-line/minimal GUI)
- Lightweight alternative to wxWidgets
- Includes debugger support

**src/qt/** - Qt 6 Widgets frontend (`ENABLE_QT=ON`, default OFF)
- Separate desktop port with the wx port's feature set: same core, same
  components, same INI option names (`config/`), same command table
  (`cmd-ids.h`, `config/cmdtab-data.cpp` generated once from the wx
  `cmdevents.cpp` handler list)
- Menus are built in code (`menu-def.cpp`); commands dispatch through
  `MainWindow::ExecuteCommand()` to `On<Name>()` handlers in
  `cmd-handlers*.cpp`; shortcuts and game keys both flow through
  `widgets::InputDispatcher`
- Renderers: software, OpenGL (`QOpenGLWidget`), Quartz 2D (macOS), SDL,
  Vulkan (run-time loader / MoltenVK), Direct3D 9/12 (Windows), Metal
  (`renderers/`); init-failure fallback chain as in wx; no HDR/deep color
- Android: `tools/android/build-android-qt.sh` builds the APK (package
  `org.visualboyadvance_m.vbam_qt`, Java/JNI glue shared with wx under
  `src/qt/android/`); GLES2 renderer (`renderers/gles-panel.*`, `ENABLE_GLES`,
  also buildable on desktop for testing), AAudio backend (`ENABLE_AAUDIO`),
  on-screen controller (`widgets/on-screen-controller.*`), SAF staging in
  `android-compat.*`
- Target: `visualboyadvance-m-qt`; tests: `vbam-qt-config-tests`; the hidden
  `--check-dialogs [rom]` flag constructs every dialog and viewer off screen

**src/libretro/** - Libretro core implementation
- RetroArch/libretro API glue layer
- Independent build system (Makefile)

**src/components/** - Reusable components
- `filters/simd128.h` - the 128-bit vector layer every display filter kernel is
  written against: SSE2 on x86, NEON on AArch64, lane-by-lane scalar emulation
  elsewhere (`VBAM_SIMD_FORCE_SCALAR`), all with SSE2 semantics so a kernel
  gives the same bytes on every backend; `vbam_simd::Enabled()` picks the
  vector or the scalar kernel at run time (tests flip it with `ForceScalar()`)
- `filters_dlssnr/` - the DLSS NR neural-rendering display filter
  (`config::Filter::kDlssNr`, INI value `dlssnr`, scale 1x) on top of
  `libdlssnr` from `third_party/dlss-nr-on-vulkan` (one static archive: libxmx,
  nr_frame, embedded weights and shaders; no Vulkan library linked, it finds
  `vkGetInstanceProcAddr` in the process); only built with
  `ENABLE_VULKAN` (the parent checks `if(TARGET dlssnr)`), and consumers get
  `VBAM_ENABLE_DLSS_NR`. It is driven like PCSX2's `GSDLSSNR`: `dlssnr::Settings`
  is nr_frame's command line (profile, then the explicit overrides, control
  mask, frame history, maximum height), the `Display/DlssNr*` options feed it,
  and the display dialogs show PCSX2's "DLSS-NR (Experimental)" group. The
  panel constructor creates the processor, the filter thread calls
  `Apply32()`, and each frame goes through three threads (features, network,
  composition); frames taller than the maximum height are filtered scaled
  down (bilinear) and scaled back up, and the picture updates with the newest
  finished frame; it queues no pass once one comes back identical to the one before
  (a still picture), and with `Display/DlssNrAdaptiveFrameRate` (default on) it spaces
  the passes out while the drawn frame rate falls short of 60 x the throttle,
  and stands down for a while when a test shows the spacing does not raise it
- `Apply32()` lays the pass down every frame and is what sets the frame rate,
  not the GPU. By default (`Display/DlssNrComposeScaled`) it works the
  correction out on the motion grid, at the maximum height, and spreads it over
  the frame -- 40% off the composition at xBRZ 9x, and it leaves the display
  filter's own detail on screen instead of replacing it with the model's
  scaled-up output; turned off it works the correction out for every pixel of
  the frame, which is the model's picture exactly and much slower.
  `NR_APPLY_MS` breaks the per-frame cost down, `NR_COMPOSE_SCALAR` takes the
  scalar loops and `NR_COMPOSE_CHECK` composes both ways and compares;
  `test/apply_bench.cpp` replays a frame dump through xBRZ and times it
- libxmx picks its kernels from the device's cooperative-matrix shapes: the Xe
  8x16x16 kernels where listed, else `_m16` builds on 16x16x16 tiles (RADV on
  RDNA3; `third_party/dlss-nr-on-vulkan/notes/phase76-rdna3.md`), else the
  portable multiply-add path
- With the Vulkan renderer the model runs on the renderer's own instance and
  device: `VKDrawingPanel` asks for Vulkan 1.3, enables the features libxmx
  needs, takes a compute queue for it and lends them via `dlssnr::ShareVulkan`
  (`xmx_adopt` / `nr_frame_adopt_vulkan`); it withdraws the share before
  destroying the device, which closes the model (`xmx_close`), and the next
  pass reopens it standalone
- The DLSS NR tree cross-builds for Android with the NDK toolchain file (standalone or
  inside `tools/android/build-android-qt.sh` and `build-android.sh`, which both pass
  `ENABLE_VULKAN=ON` and link `libdlssnr.a` into the Qt and wx APKs; on Android
  `ENABLE_VULKAN` is offered to either GUI port and checks the NDK sysroot for the
  headers); the layer defaults off there, `bin2c`/`slice` are host-compiled, and no
  device has run it yet (`third_party/dlss-nr-on-vulkan/notes/phase72-android.md`)

### Key Design Patterns

1. **Frontend/Core Separation**: The emulator cores (GB/GBA) are separate from the UI frontends. Cores should remain platform-agnostic.

2. **Modular Audio**: The APU (Audio Processing Unit) is a separate module linked by both GB and GBA cores.

3. **Build Target Structure**:
   - `vbam-core`: Static library containing GB and GBA emulators
   - `vbam-core-apu`: Audio processing
   - `vbam-core-base`: Base utilities
   - Frontend executables link against these libraries

## Development Workflow

### Commit Message Standards

**CRITICAL**: Follow the commit message format from DEVELOPER-MANUAL.md:

- Title line: max 50 characters, no period at end
- Body: wrapped at 72 characters
- Write in imperative mood (e.g., "fix", not "fixes" or "fixed")
- Always include a body; it must be independent of the title
- Sign commits with GPG (`git commit -S`)
- Always sign off (`git commit --signoff`), so the message ends with a
  `Signed-off-by:` line
- Attribute AI assistance with `Assisted-By:`, never `Co-Authored-By:`, using the
  model name and `<noreply@anthropic.com>`

Trailer order at the end of the message:

```
Assisted-By: Claude Opus 5 (1M context) <noreply@anthropic.com>
Signed-off-by: Rafael Kitover <rkitover@gmail.com>
```

**Commit prefixes** (only for non-wxWidgets GUI commits):
- `doc:` - Documentation changes
- `build:` - CMake, installdeps, build system changes
- `gb:` - Game Boy core changes
- `gba:` - Game Boy Advance core changes
- `libretro:` - Libretro core and build
- `sdl:` - SDL port (not SDL functionality in wxWidgets)
- `qt:` - Qt port (src/qt)
- `translations:` - Translation-related changes

wxWidgets GUI commits should NOT have a prefix.

**For regressions**:
```
Fix regression <PROBLEM> in <SHORT-SHA>

Description must reference the breaking change in git reference format.
```

**Closing issues**: Use `Fix #999.` in commit body to auto-close issues.

### Testing

Tests use Google Test framework:
- Core tests: `src/core/test/`
- wxWidgets tests: `src/wx/test/`
- Filter tests: `src/components/filters/test/` (`xbrz_test`: the SSE2/NEON xBRZ
  build against a scalar build of the same source, bit for bit; `filters_test`:
  every other display filter, ScaleFX and the interframe blenders, SIMD against
  scalar via `vbam_simd::ForceScalar()`; `VBAM_FILTER_BENCH=1` adds timings)
- Run with: `ctest -j --output-on-failure` from build directory

Tests are only built when `BUILD_TESTING=ON` (default) and in a git checkout.

### Debug Messages

**wxWidgets code**:
```cpp
int foo = 42;
wxLogDebug(wxT("the value of foo = %d"), foo);
```

**Core code**:
```cpp
fprintf(stderr, "debug message: %s\n", value);
```

Debug output requires `-DCMAKE_BUILD_TYPE=Debug`.

### Platform-Specific Notes

**Windows (MSVC)**:
- vcpkg handles dependencies automatically
- Use Visual Studio cmake support or `x64 Native Tools Command Prompt`
- Build with: `cmake .. -G Ninja && ninja`

**Windows (MinGW/MSYS2)**:
- Use `./installdeps` in MINGW32/MINGW64 shell
- Required for 32-bit builds (Windows XP compatibility)

**macOS**:
- Requires Xcode
- Metal shader support available on modern systems
- Use `./installdeps` with Homebrew/MacPorts
- The wx `.app` is App Sandboxed (`ENABLE_MAC_SANDBOX`, default ON):
  `tools/macOS/codesign_app` signs nested code first and the bundle last with
  `src/wx/visualboyadvance-m.entitlements` (Developer ID + hardened runtime
  under `UPSTREAM_RELEASE`, ad-hoc otherwise). Sandbox-awareness lives in
  `src/wx/macsandbox.mm` (security-scoped bookmarks for recent ROMs, picked
  directories; battery saves default to `<container home>/Saves` and a
  picked BIOS is copied into `<container home>/BIOS`, because a ROM's folder
  is not accessible in the sandbox unless the user granted the folder itself,
  and Apple's related-items mechanism was tried and refused for the `.sav`;
  a ROM passed in argv is unreadable, so `LoadGame()` asks for its folder
  through `macsandbox::RequestAccess()` and bookmarks the grant),
  `container-migration.plist` moves the unsandboxed config dir into the
  container on first launch, and the IPC link uses a file-backed segment in
  the container's `$TMPDIR` (`VBAM_LINK_FILE_SHM` in `gbaLink.cpp`) because
  sandboxed processes cannot `shm_open`/`sem_open` unprefixed names. Runtime
  detection is the `APP_SANDBOX_CONTAINER_ID` environment variable.

**Classic Mac OS (Retro68)**:
- The wx port builds for System 7 to Mac OS 9 with the Retro68 toolchains in
  `/opt/retro68`, on the wxRetro68 port (wxUniversal + QuickDraw) and its SDL3
  (sound only): `cmake .. -G Ninja -DCMAKE_BUILD_TYPE=Release
  -DCMAKE_TOOLCHAIN_FILE=/opt/retro68/m68k-apple-macos/cmake/retro68.toolchain.cmake`
  (or `powerpc-apple-macos/cmake/retroppc.toolchain.cmake`); the sysroots need a
  zlib. Outputs `VisualBoyAdvance-M.bin` (MacBinary), `.APPL` and `.dsk` (HFS
  image) in the build dir, packaged by `cmake/Retro68Application.cmake` with
  `src/wx/retro68/visualboyadvance-m.r` (SIZE, vers, BNDL) and `icons.r`
  (generated by `src/wx/retro68/make-icons.py` from `src/wx/icons/sizes`).
  Rez leaves the bundle bit clear and its own `.dsk` truncates big files, so
  `cmake/Retro68FinishApplication.cmake` sets hasBundle
  (`tools/retro68/macbinary-set-flags.c`) and makes the image with hfsutils.
- `RETRO68` / `VBAM_TARGET_RETRO68` in CMake, `__WXRETRO68__` / `macintosh` in
  code. Debugger, libretro, GL/Vulkan, LTO and bz2/lzma are off; the
  renderers are Simple, QuickDraw and SDL.
- Link (`ENABLE_LINK`, on) is the network link only: the bundled SFML runs on
  MacTCP (also answered by Open Transport). `third_party/sfml/src/SFML/Network/MacTCP/`
  is a BSD-socket layer over the `.IPP` driver (`Sockets.cpp`: async
  TCPActiveOpen/TCPSend, TCPStatus+TCPRcv, SOMAXCONN=4 passive-open streams
  per listener, UDP streams; descriptors 32-47, close with `mactcp_close()`)
  and the DNR `'dnrp'` resolver (`Resolver.cpp`, Mixed Mode on PPC), with
  `<sys/socket.h>` & co. in `MacTCP/include` exported by `sfml-network`.
  `SFML_SYSTEM_MACOS_CLASSIC`: `sf::Clock` is `Microseconds()`
  (`System/MacOS/Microseconds.hpp`), `sf::sleep` is the app's `usleep()`,
  and `System/MacOS/include/filesystem.hpp` replaces ghc::filesystem (HFS
  paths). `gbaLink.cpp` defines `VBAM_LINK_NO_IPC` (`macintosh`): IPC objects
  are process-local stand-ins and `InitIPC()` refuses; `clock_gettime`/
  `nanosleep` come from pthreads-retro68, or are shimmed on SFML without it.
- Threads: pthreads-retro68 (`~/Downloads/pthreads-retro68`, installed into
  both sysroots; cooperative Thread Manager threads) when found
  (`ENABLE_RETRO68_PTHREADS`, default ON; defines `VBAM_RETRO68_PTHREADS`
  globally, `vbam-core-base` links `pthreads-retro68::pthread`, which brings
  `ThreadsLib` on PPC). wxRetro68 built against it has `wxUSE_THREADS=1` and
  wx's own `wxThread` (`threadpsx.cpp`; its event loop yields to threads,
  `GetCPUCount()` is 1); without it `src/wx/wx-nothreads.h` stands in for
  `wxThread`/`wxMutex`/`wxSemaphore`. libstdc++ has no gthreads either way, so
  `std::thread` cannot start threads (`VBAM_NO_STD_THREAD`) and
  `std::this_thread::yield()` is a no-op: use `sched_yield()`. Filters run
  unbanded and background keyboard input stays off on Retro68 regardless.
  `posix-compat.cpp`'s `sleep`/`usleep` replace the library's weak ones: the
  main thread waits through SDL in 1 ms slices with `sched_yield()` between,
  other threads `nanosleep()`.
- `src/core/base/retro68/prefix.h` is force-included: `std::mutex` & co. on
  pthreads (`pthread_std.h`, defines `VBAM_COOPERATIVE_THREADS`) or
  single-threaded (`nothreads.h`, defines `VBAM_SINGLE_THREADED`); both define
  `VBAM_NO_THREAD_LOCAL` (use `VBAM_THREAD_LOCAL` for block-scope
  thread_locals: plain `static`, shared by the cooperative threads), and it
  undoes the Retro68 SDL3's `DrawText`/`Palette` renames.
- 68k: `-m68020 -msoft-float -Os`, because the whole application (code and
  data) is resources and a resource fork is limited to 16 MB (13 MB now); keep
  an eye on it when adding wx dependencies. PowerPC's PEF is in the data fork.
- `int32_t` is `long` there: option-backed fields are `int32_t`, and
  `MakeIntValidator()` picks the validator. On a case-insensitive disk the
  sysroot's `strings.h` is the Toolbox `Strings.h` and `<memory.h>` is
  `Memory.h`; `src/core/base/retro68/include/strings.h` covers the former.
- Runtime shims in `src/wx/retro68/`: `malloc.c` replaces Retro68's
  `malloc` (a bare `NewPtr`, whose heap walk made startup take ~9 minutes on
  a 68040) with size-class lists over 64 KB chunks; `printf-c99.cpp` gives
  newlib's printf workers `%z`/`%t`/`%j` (this newlib lacks C99 formats, and
  `wxString::Format("%zu")` printed "zu") through `-Wl,--wrap` -- on PowerPC
  XCOFF the dotted code symbols (`--wrap=._svfprintf_r`) with asm glue.
  Tested in BasiliskII (Quadra 950, Mac OS 8.1) and SheepShaver (5500 ROM);
  wxRetro68 (`~/Downloads/wxWidgets`) needed fixes for windows used before
  `Create()` (XRC hides them first) and wxUniv's null colour-button bitmap.
  `open-retry.cpp` (`--wrap=_open_r`) retries a failed create once: on the
  emulators' shared "Unix" volume (extfs) `HCreate` makes the file but answers
  fnfErr, which left empty battery saves; `wrap-glue.h` is the shared glue.
- Renderers: `QuickDraw` (`config::RenderMethod::kQuickDraw`, INI `quickdraw`,
  the Retro68 default; `retro68/quickdraw-panel.cpp` + `quickdraw-blit.cpp`)
  converts the frame into a persistent 32-bit GWorld and `CopyBits()` it to
  the window port (`wxRetro68DCImpl::GetPort()`/`SelectPort()`), falling back
  to the Simple path without a GWorld; `Simple` is the wx path.
  `SDL` (`retro68/sdl-panel.*`) runs SDL's software renderer on the Retro68
  SDL3 (`~/Downloads/SDL3-3.4.20-retro68`), whose `macosclassic` video driver
  adopts the frame's `WindowPtr` (`SDL_PROP_WINDOW_CREATE_MACCLASSIC_WINDOW_POINTER`)
  and draws at the panel's client area in that port (`..._MACCLASSIC_ORIGIN_X/Y`,
  re-read every update; `sdlmac::Sync()` keeps them and the size current). wx
  child windows are areas of their TLW's port, not Mac windows, hence the
  origin. `SDL_HINT_MACCLASSIC_EXTERNAL_EVENT_LOOP` (set in `OnInit()`, before
  any SDL video init, the display dialog's renderer list included) keeps SDL
  off WaitNextEvent, the menu bar, the cursor, Apple Events and the event mask.
- Sound: `Sound Manager` (`config::AudioApi::kSoundManager`, INI
  `soundmanager`, the Retro68 default; `audio/internal/soundmanager.cpp`)
  plays `SndPlayDoubleBuffer()` on a sampledSynth channel, refilled at
  interrupt time from an SPSC ring of volatile 32-bit indices (no RMW, no
  libatomic, no FP or Toolbox calls in the callback; A5 restored on 68k);
  16-bit stereo, or 8-bit where Gestalt reports no 16-bit sound. Pascal
  functions get upper-cased C-linkage names regardless of namespace, so give
  callbacks unique names (OpenAL's `SoundManagerDoubleBack` clashed).
- 24- and 32-bit pixels have the same values on every host (red at shift 3,
  top byte unused): the cores write 24-bit pixels as the value's low three
  bytes and the filters take the top byte of a 32-bit pixel for padding (a
  red-in-the-top-byte big-endian layout made xBRZ drop red). Code reading a
  pixel's bytes in memory must go by value.

**Linux**:
- Supported: Debian/Ubuntu, Fedora, Arch, Solus, OpenSUSE, Gentoo, RHEL/CentOS
- Run `./installdeps` for automatic dependency setup

### Cross-Compilation

**32-bit on 64-bit**: `./installdeps m32`
**Windows from Linux**: `./installdeps win32` or `./installdeps mingw-w64-x86_64`

## Branch Workflow

- Main branch: `master`
- Use `git merge --ff-only` when merging to master
- Never `git push -f` on `master`
- Keep work branches rebased on `master` during active development

## Code Standards

- C++14 with `nonstd` extensions (enforced by CMake): `nonstd::optional` and
  `nonstd::variant` (`third_party/include/nonstd`), `ghc::filesystem`, and
  `VBAM_MAYBE_UNUSED` (`core/base/maybe_unused.h`); no `if constexpr`, inline
  variables, structured bindings or `if` with an initializer. Only the Qt port
  (`src/qt`), for Qt 6, and the tests that use GoogleTest are C++17, so what
  their sources include must compile as both
- C11 standard for C code
- Use `nullptr` not `NULL`
- Follow existing code style in each subsystem
- Avoid breaking changes to save file formats or core emulation behavior without discussion

## Critical Files

- `CMakeLists.txt` - Root build configuration
- `cmake/Options.cmake` - CMake build options
- `DEVELOPER-MANUAL.md` - Development policies and release process
- `src/core/CMakeLists.txt` - Core library target definition
- `src/libretro/Makefile` - Libretro build system

## Dependencies

Core dependencies (required):
- zlib, SDL2, wxWidgets (for GUI), gettext

Optional dependencies:
- ffmpeg (recording)
- openal-soft (audio backend)
- faudio (audio backend)

Use vcpkg on Windows, `./installdeps` on supported platforms.
