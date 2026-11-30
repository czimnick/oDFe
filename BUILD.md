## Build Instructions

### windows/msvc

Install Visual Studio Community Edition 2017 or later and compile `quake3e` project from solution

`code/win32/msvc2017/quake3e.sln`

Copy resulting exe from `code/win32/msvc2017/output` directory

To compile with Vulkan backend - clean solution, right click on `quake3e` project, find `Project Dependencies` and select `renderervk` instead of `renderer`

---

### windows/msys2

Install the build dependencies:

`MSYS2 MSYS`

* pacman -Syu
* pacman -S make mingw-w64-x86_64-gcc mingw-w64-i686-gcc

Use `MSYS2 MINGW32` or `MSYS2 MINGW64` depending on your target system, then copy resulting binaries from created `build` directory or use command:

`make install DESTDIR=<path_to_game_files>`

---

### windows/mingw

All build dependencies (libraries, headers) are bundled-in

Build with either `make ARCH=x86` or `make ARCH=x86_64` commands depending on your target system, then copy resulting binaries from created `build` directory or use command:

`make install DESTDIR=<path_to_game_files>`

---

### generic/ubuntu linux/bsd

You may need to run the following commands to install packages (using fresh ubuntu-18.04 installation as example):

* sudo apt install make gcc libcurl4-openssl-dev mesa-common-dev
* sudo apt install libxxf86dga-dev libxrandr-dev libxxf86vm-dev libasound-dev
* sudo apt install libsdl2-dev

Build with: `make`

Copy the resulting binaries from created `build` directory or use command:

`make install DESTDIR=<path_to_game_files>`

---

### Arch Linux

The package `quake3e-git` can either be installed through your favourite AUR helper, or manually using these commands:

Download the snapshot from AUR:

`curl -O https://aur.archlinux.org/cgit/aur.git/snapshot/quake3e-git.tar.gz`

Extract the snapshot:

`tar xfz quake3e-git.tar.gz`

Enter the extracted directory:

`cd quake3e-git`

Build and install `quake3e-git`:

`makepkg -risc`

---

### raspberry pi os

Install the build dependencies:

* apt install libsdl2-dev libxxf86dga-dev libcurl4-openssl-dev

Build with: `make`

Copy the resulting binaries from created `build` directory or use command:

`make install DESTDIR=<path_to_game_files>`

---

### macos

* install the official SDL2 framework to /Library/Frameworks
* `brew install molten-vk` or install Vulkan SDK to use MoltenVK library

Build with: `make`

Copy the resulting binaries from created `build` directory

---

### ppc64le / ppc64 (PowerPC 64-bit)

Install the build dependencies (same as generic linux above), then build with:

`make`

The JIT compiler (`vm_powerpc.c`) supports optional ISA-level optimizations that are enabled automatically based on compiler target flags:

* **ISA 2.07 (POWER8)**: Uses direct-move instructions (`mtvsrwa`, `mfvsrwz`, `xscvdpsxws`) to eliminate memory round-trips in float/int conversions (`OP_CVIF`, `OP_CVFI`)
* **ISA 3.0 (POWER9)**: Uses hardware modulo instructions (`modsw`, `moduw`) to replace 3-instruction sequences for `OP_MODI` and `OP_MODU`

To enable these optimizations, pass the appropriate `-mcpu` flag:

`make CFLAGS='-mcpu=power8'` - enable ISA 2.07 optimizations

`make CFLAGS='-mcpu=power9'` - enable ISA 2.07 + ISA 3.0 optimizations

`make CFLAGS='-mcpu=native'` - auto-detect based on build machine (note: resulting binary may not be portable to older hardware)

Without explicit `-mcpu`, the optimizations depend on the compiler/distro defaults. The JIT gracefully falls back to baseline instruction sequences when the target ISA level is not available.

---

Several Makefile options are available for linux/mingw/macos builds:

`BUILD_CLIENT=1` - build unified client/server executable, enabled by default

`BUILD_SERVER=1` - build dedicated server executable, enabled by default

`USE_SDL=0`- use SDL2 backend for video, audio, input subsystems, enabled by default, enforced for macos

`USE_VULKAN=1` - build vulkan modular renderer, enabled by default

`USE_OPENGL=1` - build opengl modular renderer, enabled by default

`USE_OPENGL2=0` - build opengl2 modular renderer, disabled by default

`USE_RENDERER_DLOPEN=1` - do not link single renderer into client binary, compile all enabled renderers as dynamic libraries and allow to switch them on the fly via `\cl_renderer` cvar, enabled by default

`RENDERER_DEFAULT=opengl` - set default value for `\cl_renderer` cvar or use selected renderer for static build for `USE_RENDERER_DLOPEN=0`, valid options are `opengl`, `opengl2`, `vulkan`

`USE_SYSTEM_JPEG=0` - use current system JPEG library, disabled by default

Example:

`make BUILD_SERVER=0 USE_RENDERER_DLOPEN=0 RENDERER_DEFAULT=vulkan` - which means do not build dedicated binary, build client with single static vulkan renderer

---

### Record system server (oDFe.rs.ded)

The record system (`USE_RECORDSYSTEM=1`, see [Record system](README.md#record-system)
and [tests/README.md](tests/README.md)) is built into
the dedicated server only. It ships as a **separate** binary next to the plain
server:

* `oDFe.ded.<arch>` - the plain dedicated server, unchanged: no record system and no
  new dependencies. Building with default options keeps producing exactly this
  artifact.
* `oDFe.rs.ded.<arch>` - the record system server: same engine, plus the record
  system, built with `USE_RECORDSYSTEM=1 BUILD_CLIENT=0`. It needs libcurl only.

Both binaries have their own name and their own build directory
(`build/release-<platform>-<arch>` and `build/release-<platform>-<arch>-rs`), so
`make` of one variant never mixes object files with the other and no `make clean`
is needed when switching. `make install DESTDIR=<dir>` installs both next to each
other.

#### Static record system server (recommended for distribution)

The record system server links libcurl, its TLS library and zlib **statically** with
`RS_STATIC=1`, so the binary has no `libcurl`, `libssl` or `libcrypto` runtime
dependency. Build the static libcurl prefix once with the helper script (it downloads
a pinned libcurl release, verifies its checksum and builds it with CMake; the prefix
path is printed on stdout):

```sh
curl_prefix=$(scripts/build-curl-static.sh)        # host arch
make BUILD_CLIENT=0 USE_RECORDSYSTEM=1 RS_STATIC=1 RS_CURL_PREFIX="$curl_prefix"
```

The script needs a POSIX shell, `curl` or `wget`, `tar`, CMake, `make` and a C
compiler; its header lists all variables (`ARCH`, `PREFIX`, `OPENSSL_ROOT_DIR`, ...).
`ARCH=x86` builds the 32-bit i386 prefix with `-m32` (needs `gcc-multilib` and the
32-bit libraries). On Linux and macOS libcurl uses OpenSSL (Linux needs its development
files, macOS `brew install openssl@3`); on MSYS2 libcurl is built with Schannel instead,
so no OpenSSL libraries are needed there.

The static prefix may also be prepared by hand. It has to contain `include/curl/curl.h`,
`lib/libcurl.a`, on Linux/macOS `lib/libssl.a` and `lib/libcrypto.a`, and `lib/libz.a` on
Linux/Windows. Point `RS_CURL_PREFIX` at that directory.

CMake does the same with `-DRS_STATIC=ON -DRS_CURL_PREFIX=<prefix>`. The MSVC solution
has no record system configuration: the Windows record system server is MinGW-only.

#### Data layer and build options

The record system reaches its data through one data layer (`code/recordsystem/rs_data.h`).
Its backends are plug-ins. The cvar `rs_data_backend` selects one by name at start
(latched, see [docs/recordsystem-http.md](docs/recordsystem-http.md)):

* `http` (the default): the in-game API ([docs/ingame-api/openapi.yaml](docs/ingame-api/openapi.yaml); q3df.org is the reference deployment).
* `null`: no data. Every call answers "unavailable", the record system stays inactive
  and the server runs as usual.

Adding a backend: [code/recordsystem/README.md](code/recordsystem/README.md), "Adding a
data backend".

* `make BUILD_CLIENT=0 USE_RECORDSYSTEM=1` needs libcurl only: development libcurl
  through `pkg-config libcurl` or `curl-config`.
* Static libcurl for distribution: see the section above. CMake: `-DRS_STATIC=ON
  -DRS_CURL_PREFIX=<prefix>`. Tested: macOS arm64 (static libcurl 8.23.0 with OpenSSL;
  the server binary grows from 1.0 MB with the dynamic libcurl to 6.8 MB). Not built by
  the author: Linux i386/x86_64/arm64, MSYS2/MinGW (Schannel), the CMake static path,
  GitHub CI.

#### Runtime files

The server needs no database file and no database credentials. Its only state file is
`<fs_homepath>/defrag/rs_server.key`, created at the first start (see
[docs/recordsystem-getting-started.md](docs/recordsystem-getting-started.md) and
[docs/recordsystem-http.md](docs/recordsystem-http.md)). The cvars are described in
[docs/recordsystem.cfg.example](docs/recordsystem.cfg.example).

#### In-game login

Players log in with a one-time device code, not with a password: `!login` prints a
code, the player confirms it on `rs_login_url` (default `https://q3df.org/link`) while
logged in, and the server polls the API server for the confirmed code. A
code is valid 10 minutes. The flow, the limits and the API calls are in
[docs/recordsystem-login.md](docs/recordsystem-login.md). While the API cannot start a
login, `!login` answers `login service not available (contact an admin)`.

| cvar | default | meaning |
| --- | --- | --- |
| `rs_login_url` | `https://q3df.org/link` | confirm page shown with the code |
| `rs_login_password` | `0` | `0`: passwords are swallowed (device login only); `1`: the `login <user> <pass>` is accepted where the data backend has passwords (the http backend has none, so there it has no effect) |
