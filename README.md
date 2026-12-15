<!-- START doctoc generated TOC please keep comment here to allow auto update -->
<!-- DON'T EDIT THIS SECTION, INSTEAD RE-RUN doctoc TO UPDATE -->

- [Visual Boy Advance - M](#visual-boy-advance---m)
  - [System Requirements](#system-requirements)
  - [Building](#building)
  - [Visual Studio Code Support](#visual-studio-code-support)
  - [Dependencies](#dependencies)
  - [CMake Options](#cmake-options)
  - [Contributing](#contributing)

<!-- END doctoc generated TOC please keep comment here to allow auto update -->

# Visual Boy Advance - M

Game Boy and Game Boy Advance Emulator

Our Discord server is [here](https://discord.gg/EpfxEuGMKH).

Windows and Mac builds are in the [releases tab](https://github.com/visualboyadvance-m/visualboyadvance-m/releases).

<!--
The forums are [here](https://board.visualboyadvance-m.org/).
-->

Nightly builds for Windows, macOS, Libretro and Android are at
[https://nightly.visualboyadvance-m.org/](https://nightly.visualboyadvance-m.org/).

<!--
[![Get it from flathub](https://dl.flathub.org/assets/badges/flathub-badge-en.svg)](https://flathub.org/apps/com.vba_m.visualboyadvance-m)
[![Get it from the Snap Store](https://snapcraft.io/static/images/badges/en/snap-store-black.svg)](https://snapcraft.io/visualboyadvance-m)
-->

**PLEASE TEST THE NIGHTLY OR MASTER WITH A FACTORY RESET BEFORE REPORTING
ISSUES**

Your distribution may have packages available as well, search for
`visualboyadvance-m` or `vbam`.

To build from source, see below.

If you are having issues, try resetting the config file first, go to `Help ->
Factory Reset`.

## System Requirements

Windows XP+, macOS or Linux.

Older and weaker systems may not be able to run the higher level xBRZ and
ScaleFX scalers.

For Windows XP install:

- [DirectX June 2010 Redist](https://www.microsoft.com/en-au/download/details.aspx?id=8109)
- [Visual C++ runtimes all-on-one pack for January 2021](https://cachemiss.com/files/Visual-C-Runtimes-All-in-One-Jan-2021.zip)

## Building

The basic formula to build vba-m is:

```bash
git clone https://github.com/visualboyadvance-m/visualboyadvance-m
cd visualboyadvance-m

./installdeps # On Linux, macOS or MSYS2

mkdir build
cd build
cmake .. -DCMAKE_BUILD_TYPE=Release -G Ninja
ninja
```

If `./installdeps` does not work, you may need to install dependencies manually,
see below for the list. `./installdeps` also works on MSYS2.

For builds using automatically downloaded vcpkg packages for dependencies on
macOS or Linux use:

```bash
cmake .. -DVCPKG_TARGET_TRIPLET=**<SYSTEM>** -DCMAKE_BUILD_TYPE=Release -G Ninja
```
, where **SYSTEM** is one of:

- x64-linux,
- arm64-linux,
- arm64-macos,
- x64-macos

. For Android set `ANDROID_HOME` and `ANDROID_NDK_HOME` and use:

- arm64-android
- arm-neon-android
- x64-android
- x86-android
- riscv64-android

. On Windows, vcpkg is the default and that is handled automatically.

If you are in an MSYS2 shell, the MSYS2 package dependencies installed via
`./installdeps` are the default, unless you pass
`-DVCPKG_TARGET_TRIPLET=**<MSYS2-ENVIRONMENT>** which is one of:

- x64-mingw-static (for MINGW64, UCRT64 or CLANG64),
- x86-mingw-static (for Windows XP builds using a MINGW32 toolchain.)

You can download a MINGW32 toolchain for XP
[here](https://cachemiss.com/files/MinGW32-GCC-16.2.0-XP.7z) and extract it to
`C:\msys64`.

A `VCPKG_ROOT` is automatically created as a sibling of the project directory,
unless you set it to something else in your environment.

## Visual Studio Code Support

Make sure the
[C/C++](https://marketplace.visualstudio.com/items?itemName=ms-vscode.cpptools)
and [CMake
Tools](https://marketplace.visualstudio.com/items?itemName=ms-vscode.cmake-tools)
extensions are installed.

Add the following to your `settings.json`:

```json
{
    "cmake.configureOnOpen": true,
    "cmake.preferredGenerators": [ "Ninja" ]
}
```
.

## Dependencies

You will need the following:

- C++ and C compiler and binutils,
- CMake.

And the following development libraries,

all platforms, required:

- zlib,
- Gettext and gettext-tools,
- SDL3 or SDL2,
- wxWidgets,
- bzip2,
- xz/lzma,

optional:

- FFmpeg,
- OpenAL-Soft,
- Lua,
- FAudio,
- Vulkan,

on Linux you will also need:

- glibc-devel,
- mesa,
- GTK3,
- XOrg,
- Wayland,

on macOS you will need MoltenVK for Vulkan support.

## CMake Options

The CMake code tries to guess reasonable defaults for options, but you can
override them, for example:

```shell
cmake .. -DCMAKE_BUILD_TYPE=Release -DENABLE_LINK=NO -G Ninja
```

Here is the list:

| **CMake Option**                 | **What it Does**                                                                   | **Defaults**                                      |
|----------------------------------|------------------------------------------------------------------------------------|---------------------------------------------------|
| `ENABLE_WX`                      | Build the wxWidgets port                                                           | ON                                                |
| `ENABLE_QT`                      | Build the Qt 6 port                                                                | OFF                                               |
| `ENABLE_SDL`                     | Build the SDL port                                                                 | ON - Linux/BSD, OFF - rest                        |
| `ENABLE_LIBRETRO`                | Build the libretro core                                                            | ON (OFF - Retro68)                                |
| `ENABLE_LINK`                    | Enable GBA/GB linking functionality                                                | ON (OFF - Android)                                |
| `ENABLE_UPNP`                    | Forward the link server port on the router with UPnP (miniupnpc)                   | ON with ENABLE_LINK (OFF - Retro68)               |
| `BUILD_TESTING`                  | Build the tests                                                                    | ON (OFF - Android, Retro68, not a git checkout)   |
| `UPSTREAM_RELEASE`               | Official release build: release CPU tuning, codesigning, release zips              | OFF                                               |
| `NIGHTLY_BUILD`                  | Nightly build: check the nightly server for updates                                | OFF                                               |
| `TRANSLATIONS_ONLY`              | Build only the translations.zip and nothing else                                   | OFF                                               |
| `COMPILE_ONLY`                   | Compile the sources only, do not link the programs                                 | OFF                                               |
| `ENABLE_LTO`                     | Compile with Link Time Optimization                                                | ON except Debug builds, MinGW GCC                 |
| `ENABLE_WERROR`                  | Treat compiler warnings as errors                                                  | ON in CI, OFF - rest                              |
| `VCPKG_TARGET_TRIPLET`           | The vcpkg triplet to build with, e.g. `x64-linux`; setting it uses vcpkg on any OS | *-windows-static - MSVC, unset - rest             |
| `VCPKG_BINARY_PACKAGES`          | Download/use vcpkg binary packages (when using vcpkg)                              | ON                                                |
| `VCPKG_SOURCE_PACKAGES`          | Build vcpkg deps from source when binary packages are not available                | ON                                                |
| `NO_VCPKG_UPDATES`               | Use the vcpkg checkout and installed ports as they are: no updates or installs     | OFF                                               |
| `VCPKG_OVERLAY_PORTS`            | vcpkg overlay ports directory or git URL, empty for none                           | VBA-M's vcpkg-overlay                             |
| `ENABLE_STATIC`                  | Try to link as many libraries statically as possible                               | ON - MinGW/MSYS2, `*-static` triplets, OFF - rest |
| `DISABLE_MACOS_PACKAGE_MANAGERS` | Do not use the detected Nix/Homebrew/MacPorts/Fink on macOS (without vcpkg)        | OFF                                               |
| `ENABLE_SDL3`                    | Use SDL3 not SDL2                                                                  | ON if detected (required on Android)              |
| `ENABLE_GENERIC_FILE_DIALOGS`    | Use wxWidgets' generic file dialogs, not the native ones                           | OFF                                               |
| `DISABLE_OPENGL`                 | Build without OpenGL: no OpenGL renderers, OpenGL ES or EGL                        | OFF                                               |
| `ENABLE_GLES`                    | Enable the OpenGL ES 2 renderer (wx: Android, Linux/BSD; Qt port)                  | ON - Android, ARM Linux                           |
| `ENABLE_VULKAN`                  | Enable Vulkan video output                                                         | ON if detected (not 32-bit Windows)               |
| `ENABLE_MOLTENVK`                | Use MoltenVK for Vulkan on macOS                                                   | ON if detected                                    |
| `ENABLE_METAL`                   | Build the Metal shaders (macOS); set ON, a missing Metal compiler is an error      | ON (off with a warning if no Metal compiler)      |
| `ENABLE_DIRECT3D`                | Enable Direct3D 9 video output (Windows only)                                      | ON - Win                                          |
| `ENABLE_DIRECT3D11`              | Enable the Direct3D 11 HDR path of the Simple renderer (wx, Windows only)          | ON - Win (OFF - XP)                               |
| `ENABLE_DIRECT3D12`              | Enable Direct3D 12 video output (Windows only)                                     | ON - Win (OFF - XP)                               |
| `ENABLE_WAYLAND_PROTOCOLS`       | Generate Wayland protocol client glue for HDR and viewporter (wx, Linux/BSD)       | ON if detected                                    |
| `NO_WAYLAND`                     | Build the wx port without Wayland support                                          | ON if GTK has no Wayland                          |
| `ENABLE_DEBUGGER`                | Enable the debugger (required by the SDL port)                                     | ON (OFF - Android, Retro68)                       |
| `ENABLE_LUA`                     | Enable Lua scripting (wx and Qt ports)                                             | ON if detected                                    |
| `ENABLE_ASAN`                    | Use AddressSanitizer (GCC/Clang: Debug builds only)                                | OFF                                               |
| `ENABLE_BZ2`                     | Enable bzip2 .bz2 archive support                                                  | ON (OFF - Retro68)                                |
| `ENABLE_LZMA`                    | Enable lzma .xz archive support                                                    | ON (OFF - Retro68)                                |
| `ENABLE_LIRC`                    | Enable LIRC support (SDL port)                                                     | OFF                                               |
| `ENABLE_FFMPEG`                  | Enable ffmpeg A/V recording (wx and Qt ports)                                      | ON if detected                                    |
| `ENABLE_ONLINEUPDATES`           | Enable online update checks (wx port)                                              | ON                                                |
| `ENABLE_WXSPARKLE`               | Use wxSparkle for online updates, OFF for WinSparkle/Sparkle (Win/macOS)           | ON                                                |
| `ENABLE_GBA_LOGGING`             | Enable extended GBA logging                                                        | ON                                                |
| `ENABLE_OPENAL`                  | Enable openal-soft sound output (wx and Qt ports)                                  | ON if detected (OFF - 32-bit MinGW, macOS vcpkg)  |
| `ENABLE_XAUDIO2`                 | Enable xaudio2 sound output (wx and Qt ports, Windows only)                        | ON - Win (OFF - clang-cl)                         |
| `ENABLE_FAUDIO`                  | Enable faudio sound output (wx and Qt ports)                                       | ON if detected                                    |
| `ENABLE_AAUDIO`                  | Enable AAudio sound output (wx and Qt ports, Android only)                         | ON - Android                                      |
| `ENABLE_ASM`                     | Enable the x86 ASM options below                                                   | OFF (ON - 32-bit Win release)                     |
| `ENABLE_ASM_CORE`                | Enable the x86 ASM CPU core (experimental)                                         | OFF                                               |
| `ENABLE_ASM_SCALERS`             | Enable the x86 ASM graphics filters                                                | value of `ENABLE_ASM`                             |
| `ENABLE_MMX`                     | Enable the MMX graphics filters (with `ENABLE_ASM_SCALERS`)                        | value of `ENABLE_ASM`                             |
| `ENABLE_MAC_SANDBOX`             | Sign the macOS .app with App Sandbox entitlements                                  | ON - macOS                                        |
| `BUNDLE_DYLIBS`                  | Bundle dylibs into the .app on macOS                                               | OFF (ON - `UPSTREAM_RELEASE`)                     |
| `ENABLE_RETRO68_PTHREADS`        | Use pthreads-retro68 on classic Mac OS (Retro68)                                   | ON - Retro68                                      |
| `ZIP_SUFFIX`                     | Suffix for the release zip names, e.g. `-somebranch`                               | empty                                             |

Settings that used to start with `VBAM_` no longer do: `VBAM_STATIC` is now
`ENABLE_STATIC`, and the others (`VBAM_FETCH_TEST_ROMS`, `VBAM_TEST_GBA_ROM`,
`VBAM_UPDATER_CHANNEL`, `VBAM_ANDROID_KEYSTORE` and so on) just drop the
prefix. An old name still works, with a deprecation warning.

Note for distro packagers, we use the CMake module
[GNUInstallDirs](https://cmake.org/cmake/help/latest/module/GNUInstallDirs.html)
to configure installation directories.

On Linux or macOS, to use a different version of wxWidgets, set
`wxWidgets_CONFIG_EXECUTABLE` to the path to the `wx-config` script you want to
use.

## Contributing

See the [Developer Manual](/DEVELOPER-MANUAL.md).
