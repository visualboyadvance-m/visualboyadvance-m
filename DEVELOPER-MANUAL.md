<!-- START doctoc generated TOC please keep comment here to allow auto update -->
<!-- DON'T EDIT THIS SECTION, INSTEAD RE-RUN doctoc TO UPDATE -->

- [visualboyadvance-m Developer Manual](#visualboyadvance-m-developer-manual)
  - [Issues Policies](#issues-policies)
    - [Processing New Issues](#processing-new-issues)
    - [Resolving Issues](#resolving-issues)
  - [Pull Request and Commit Policies](#pull-request-and-commit-policies)
    - [Commit Message](#commit-message)
    - [Collaboration on a Branch](#collaboration-on-a-branch)
    - [Commits from Maintainers](#commits-from-maintainers)
  - [Miscellaneous](#miscellaneous)
    - [Debug Messages](#debug-messages)
  - [Release Process](#release-process)
    - [Certificates](#certificates)
    - [Release Commit and Tag](#release-commit-and-tag)
    - [64-bit Windows Binary](#64-bit-windows-binary)
    - [32-bit Windows Binary](#32-bit-windows-binary)
    - [ARM64 Windows Binary](#arm64-windows-binary)
    - [macOS Binary](#macos-binary)
    - [Final steps](#final-steps)

<!-- END doctoc generated TOC please keep comment here to allow auto update -->

## visualboyadvance-m Developer Manual

Here we will keep notes about our development process, policies and environment
setup guides.

### Issues Policies

#### Processing New Issues

Follow the following steps to process newly submitted issues:

- Edit the user's post to remove any links to illegal content such as ROM files.

- Edit the user's post to remove unused template sections etc.. Rephrase the
  issue title if it needs to be clarified.

- Label the issue as a question, bug or enhancement. This label can be changed
  later upon clarification if necessary.

- Add any other relevant labels, for example for the code subsystem.

- If it is strongly related to a work by a developer that you know of, assign
  them to the issue. If this is not the case, they can be unassigned.

- Ask the user for clarification of any details if needed.

#### Resolving Issues

- An issue is resolved by closing it in GitHub. A commit that fixes the issue
  should have the following line near the end of the body of the commit message:
```
Fix #999.
```
  This will automatically close the issue and assign the closing commit in the
  GitHub metadata when it is merged to master. The issue can be reopened if
  needed.

- A commit that is work towards resolving an issue, should have the issue number
  preceded by a pound sign either at the end of a commit message title, if it is
  of primary relevance to the issue, or the body otherwise.

### Pull Request and Commit Policies

#### Commit Message

Follow these guidelines always:

https://tbaggery.com/2008/04/19/a-note-about-git-commit-messages.html

, the description of your work should be in the **commit message NOT the pull
request description**.

The title line must be no more than 50 characters and the description must be
wrapped at 72 characters. Most commit message editor interfaces will help you
with this. The title line must not end with a period.

Write everything in the imperative mood, e.g. change, fix, **NOT** changes,
changed, fixed, fixes etc..

A commit message must always have a title and a description, the description
must be independent of the title line, the information in the title line must be
restated in the description.

The commit message should any important changes in general, not necessarily the
specifics of the code changes.

The commit title line should be prefixed with an area, unless it involves the
wxWidgets GUI app, in which case it should **NOT** have a prefix.

If the commit is a user-facing functionality change or enhancement, the title
line of the commit must be a non-technical description of this change. For
example "Mute on speedup" because this will go into the changelog.

The text after the area prefix should not be capitalized.

Please use one of these area prefixes for non-main-GUI-app commits:

- doc: documentation, README.md etc..
- build: CMake, installdeps, preprocessor compatibility defines, compatibility
  headers, any dependencies, macOS build system etc..
- gb: the GameBoy emulator core or changes related to it.
- gba: the GameBoy Advance emulator core or changes related to it.
- libretro: the libretro core glue and build.
- sdl: anything for the SDL port, but **NOT** SDL functionality in GUI
- translations: anything related to translations.
- tests: any work on the test suite.

. Add other areas here if needed.

If a commit fixes a regression, use a title line such as:

```console
Fix regression <PROBLEM> in <SHORT-SHA>
```
, you can get the short SHA from `git log --oneline -100` or similar.

The commit description for a regression must refer to the breaking change in
reference format, which you can get from e.g. `git log --format=reference -20`.

#### Working on Pull Requests

When opening a pull request, push your branch to our repository if you were
given access, or a branch in your fork if you have not yet been given access. Do
**NOT** use `master`, use a specific branch.

If you are using a fork, set up your workflow like this:

```bash
git clone git@github.com:visualboyadvance-m/visualboyadvance-m
git remote add fork git@github.com:<your-GitHub-user>/visualboyadvance-m
git fetch --all --prune
git checkout -b your-work-branch-name
git commit -a --verbose --signoff -S
```
.

The `-S` flags tells Git to sign your commit with GnuPG. If you do not have a
GnuPG key, you will need to create one and upload it to a keyserver. I recommend
removing the password on your private key to not deal with `gpg-agent` and all
of this stuff.

All of this works fine on Windows, just install `GnuPG.GnuPG` from WinGet.

Your first push will then be:

```bash
git push -u fork HEAD
```
.

Subsequent commits will then be:

```bash
git commit -a --verbose --amend --reset-author --signoff -S
git push -f
```

. Please push frequently so that we can track your progress and review it.

Make sure the git history in your branch is clean and logical, edit when
necessary with `rebase -i`. In most cases a single commit with all of the
changes will be good. Sometimes you may want to split it up into multiple
logical commits for a large work, but a single commit is also fine if the title
line encapsulates all of the work for the changelog.

See the previous section on how to write commit messages.

#### Collaboration on a Branch

To update when multiple people are working on a git branch, keep a couple of
things in mind:

- Always `push -f` unless you're adding a commit on top. And it's almost always
  better to edit the history than to add more commits. Never add commits fixing
  previous commits, only improving or adding to them.

- To update when someone else updated the branch with a `git push -f`:

```bash
git status # should be clean, with your work having been already pushed
git fetch --all --prune
git reset --hard origin/<work-branch-name>
```
.

- While actively working on a branch, keep it rebased on top of master, like
  this:

```bash
git fetch --all --prune
git rebase origin/master
git push -f
```

. You may sometimes need to fix conflicts, follow the instructions.

#### Commits from Project Members

Maintainers and project members can commit directly to master.

Make your best attempt to follow these general guidelines:

- Things that are a minor fix or improvement that does not require discussion
  can be committed directly, keeping the following guidelines in mind.

- Bigger new features, code refactors and changes in architecture should go
  through the PR process. Discussion on the Discord server is also fine.

- Absolutely **NEVER** `git push -f` on `master`. If you make a mistake, use
  `git revert` or push a fix commit.

- Push code changes to a branch first, with a PR opened or not, so they can run
  through the CI. When you open the commit in GitHub there is a little icon in
  the upper left corner that shows the CI status for this commit. 

Once the CI is clear, you can merge your branch like this:

```bash
git push -f
git checkout master
git merge --ff-only <your-work-branch-name>
git push
git branch -D <your-work-branch-name>
git push origin ':refs/heads/your-work-branch-nbame'
```

. The last line there deletes the remote branch.

Never `git merge` `master` into your branch, rebase on top of it.

Never `git merge` your branch into `master`, fast-forward commits only on
`master`, unless there is a legitimate reason to use a merge, like a dissimilar
remote fork.

### Miscellaneous

#### Debug Builds

Pass `-DCMAKE_BUILD_TYPE=Debug` to CMake to make a debug build with console
debug messages etc.. On Windows use `devenv /debugexe visualboyadvance-m.exe
<args>` to open it in the Visual Studio debugger.

### Release Process

#### GnuPG Key

You will need to create a GnuPG key for signing your commits and release tags,
and upload it to a keyserver.

Make sure to install GnuPG on all environments where you will be making commits
and tags.

Upload your public key to GitHub in the settings.

#### Certificates

Make sure you have set up a Windows code signing certificate with the right
password and a Mac 'Developer ID Application' certificate.

The Windows code signing certificate is optional, if you have one put it into
`~/.codesign/windows_comodo.pkcs12` as a PKCS12 file that is password protected,
and put the password for it into `~/.codesign/windows_comodo.pkcs12.password`.

For the Android APKs you will need a signing keystore. The build looks for one
at `~/.codesign/android_debug.keystore`, make it with:

```bash
mkdir -p ~/.codesign
keytool -genkeypair -keystore ~/.codesign/android_debug.keystore \
        -storetype PKCS12 -storepass android -keypass android \
        -alias androiddebugkey -keyalg RSA -keysize 4096 -validity 10950
```

, which will prompt for a name and organization to put in the certificate. Any
answers will do, nothing checks them.

The store password, the key password and the alias have to be the ones the
build signs with. Those default to `android`, `android` and `androiddebugkey`,
which is what the command above uses. To sign with something else, set
`ANDROID_KEYSTORE_PASS` and `ANDROID_KEY_ALIAS` to match it, or point
`ANDROID_KEYSTORE` at an entirely different keystore.

Keep this keystore. Android will not upgrade an installed app with a package
signed by a different key, so a lost keystore means everyone has to uninstall
and reinstall.

#### Release Commit and Tag

Once you are sure you're ready to release, and you are in a git clone on master
with a clean working tree, use the cmake script to make the release commit and
tag:

```bash
mkdir build && cd build
cmake .. -DTAG_RELEASE=TRUE
```
, follow the instructions to edit the `CHANGELOG.md` and then push the release:

To reiterate, **make sure you edit the `CHANGELOG.md`** to remove any
non-user-facing changes before you make the release commit.

```bash
git push
git push --tags
```

If you don't want to push the release, to back out the change do:

```bash
cmake .. -DTAG_RELEASE=UNDO
```

#### 64-bit Windows Binary

For this you will preferably need the PowerShell environment setup described
[here](https://github.com/rkitover/windows-dev-guide), or by starting the `x64
Native Tools Command Prompt` from your Start Menu. You must build with the v143
toolset or Visual Studio 2022. The new toolset does not produce binaries that
work on Windows 8/7.

```powershell
mkdir build-msvc64
cd build-msvc64
cmake .. -DCMAKE_BUILD_TYPE=Release -DUPSTREAM_RELEASE=TRUE -G Ninja
ninja
```

Collect the following files for the release:

- `visualboyadvance-m-Win-x86_64.zip`
= `vbam-libretro-Win-x86_64.zip`
- `translations.zip`
.

#### 32-bit Windows Binary

The 32-bit build is a legacy build for Windows XP compatibility. You will need a
special MinGW toolchain to build it. Install MSYS2 and extract
[this](https://cachemiss.com/files/MinGW32-GCC-16.2.0-XP.7z) archive into `C:\msys64`.

From a shell as described in the previous section, run:

```bash
mkdir build-winxp
cd build-winxp
cmake .. -DVCPKG_TARGET_TRIPLET=x86-mingw-static -DCMAKE_BUILD_TYPE=Release -DUPSTREAM_RELEASE=TRUE -G Ninja
ninja
```
. Collect these files for the release:

- `visualboyadvance-m-Win-x86_32.zip`
= `vbam-libretro-Win-x86_32.zip`
- 'translations.zip'
.

#### ARM64 Windows Binary

You will need the MSVC ARM64 cross toolchain to build this binary, unless you
are using an ARM64 device. Install it from the Visual Studio Installer.

Use the `vcvarsall.bat` script with the `amd64_arm64` argument as described
[here](https://learn.microsoft.com/en-us/cpp/build/building-on-the-command-line?view=msvc-170)
or some analogous mechanism.

From there the process is the same as for the 64-bit build, collect the
following files for the release:

- `visualboyadvance-m-Win-arm64.zip`
= `vbam-libretro-Win-arm64.zip`
- 'translations.zip'
.

#### macOS Binary

Install the latest Xcode for your OS.

You will need bash from Homebrew/nix/MacPorts/whatever to run the build script.

You will need a codesigning certificate from Apple, which you will be able to
generate once you join their developer program from XCode. This is the
certificate of the type 'Developer ID Application' stored in your login
keychain.

If you are not using a GUI session, you will need to use a method to unlock your
login keychain before building so that your codesigning certificate can be used.
Adding the certificate and key to the System keychain is also a method that some
people use.

To unlock your keychain on login, you can add something like this to your
`~/.zshrc`:

```bash
security unlock-keychain -p "$(cat ~/.login-keychain-password)" login.keychain
```
, with your login password in that file.

For notarization to work, you will need to create an app-specific password on
https://appleid.apple.com , get your Team ID from your Apple Developer account,
and store them with this command:

```bash
xcrun notarytool store-credentials AC_PASSWORD \
               --apple-id you@domain.com \
               --team-id <DeveloperTeamID> \
               --password <secret_app_specific_2FA_password> \
               --keychain ~/Library/Keychains/login.keychain-db
```
. The `--keychain` option stores the credentials in your login keychain file.
Without it, `notarytool` stores them in the data protection keychain, which is
available only in a GUI login session, so a build run over SSH, from cron or
from a launchd daemon fails to notarize with `No Keychain password item found
for profile: AC_PASSWORD`. The build finds the credentials in the login
keychain file without any extra options.

A build run from a launchd daemon also needs the `SessionCreate` key set to
`true` in the daemon's plist. Without it the daemon gets the system keychain
search list, which does not include your login keychain, and codesigning fails
with `The specified item could not be found in the keychain` even after the
keychain is unlocked.

Once all of this is set up, run:

```bash
tools/osx/builder
```
, this will take a while because it builds all of the dependencies.

Then run it again as:

```bash
tools/osx/builder -intel
```

, to generate the x64 binary.

Collect the following files from `~/vbam-build-mac-arm64/project`:

- `visualboyadvance-m-Mac-ARM64.zip`
= `vbam-libretro-Mac-arm64.zip`
- 'translations.zip'

, and from `~/vbam-build-mac-x86_64/project`:

- `visualboyadvance-m-Mac-x86_64.zip`
= `vbam-libretro-Mac-x86_64.zip`
.

#### Android APKs

Install the Android SDK and NDK and point `ANDROID_HOME` and `ANDROID_NDK_HOME`
at them. The NDK carries its own compilers for every ABI, so nothing needs to be
installed from your distribution for the cross builds.

Signing happens as part of the build, but only when `UPSTREAM_RELEASE` is set,
and only if the keystore from the [Certificates](#certificates) section exists.
Without it the build still finishes and warns, leaving packages that Android
will refuse to install. Make the keystore first.

Build each of the five Android triplets in its own build directory:

```bash
for triplet in arm64-android arm-neon-android x64-android x86-android riscv64-android; do
    mkdir -p build-$triplet && (
        cd build-$triplet
        cmake .. -DVCPKG_TARGET_TRIPLET=$triplet -DCMAKE_BUILD_TYPE=Release \
                 -DUPSTREAM_RELEASE=TRUE -G Ninja
        ninja
    )
done
```

. The NDK supports riscv64 only from API 35 and ships no lower toolchain for
it, while these builds default to API 28. If the riscv64 build fails to find a
compiler, add `-DANDROID_PLATFORM=android-35` to its cmake line.

Each build leaves a signed package at the top of its own build directory, named
for the ABI it holds. Collect:

- `visualboyadvance-m-ARM64.apk`
- `visualboyadvance-m-ARM32.apk`
- `visualboyadvance-m-x86_64.apk`
- `visualboyadvance-m-x86_32.apk`
- `visualboyadvance-m-RISCV64.apk`
.

#### Final steps

Go to the github releases tab, and make a release for the tag you pushed
earlier.

Put any notes to users and distro maintainers into the description as well as
the generated entries from `CHANGELOG.md` you edited earlier.

Upload all files collected during the earlier builds, the complete list is:


- `translations.zip`
- `vbam-libretro-Win-x86_32.zip`
- `vbam-libretro-Win-x86_64.zip`
- `vbam-libretro-Win-ARM64.zip`
- `vbam-libretro-Mac-ARM64.zip`
- `vbam-libretro-Mac-x86_64.zip`
- `visualboyadvance-m-Win-x86_64.zip`
- `visualboyadvance-m-Win-x86_32.zip`
- `visualboyadvance-m-Win-ARM64.zip`
- `visualboyadvance-m-Mac-ARM64.zip`
- `visualboyadvance-m-Mac-x86_64.zip`
- `visualboyadvance-m-ARM64.apk`
- `visualboyadvance-m-ARM32.apk`
- `visualboyadvance-m-x86_64.apk`
- `visualboyadvance-m-x86_32.apk`
- `visualboyadvance-m-RISCV64.apk`

. Update the winsparkle `appcast.xml` by running this cmake command:

```bash
cmake .. -DUPDATE_APPCAST=TRUE
```
, and push it to the org repository `visualboyadvance-m.github.io`.

Announce the release on reddit r/emulation.
