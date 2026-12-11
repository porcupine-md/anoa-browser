# Building anoa

anoa is C++20 and builds with CMake (3.20+) into one executable, `build/anoa` (`build/Release/anoa.exe` with the
Visual Studio generator). The only third-party code is vendored in `third_party/`: nlohmann/json (header-only) and
the SQLite amalgamation (for reading other browsers' cookie stores). There is no install rule: copy the binary
where you want it.

## Dependencies

**Ubuntu / Debian** (Ubuntu 22.04+, Debian 12+):

```sh
sudo apt install build-essential cmake pkg-config libwebkit2gtk-4.1-dev libgtk-3-dev zlib1g-dev
sudo apt install xvfb          # optional: --headless without a display, and the test suites
```

**Fedora:**

```sh
sudo dnf install gcc-c++ cmake pkgconf-pkg-config webkit2gtk4.1-devel gtk3-devel zlib-devel
sudo dnf install xorg-x11-server-Xvfb   # optional
```

**Arch:**

```sh
sudo pacman -S --needed base-devel cmake pkgconf webkit2gtk-4.1 gtk3 zlib
sudo pacman -S --needed xorg-server-xvfb   # optional
```

CMake looks for `webkit2gtk-4.1` (libsoup 3) and falls back to `webkit2gtk-4.0` on older distributions.

**macOS** (14+ to run; the deployment target is 14.0): the Xcode command line tools (`xcode-select --install`) and
CMake (`brew install cmake`). WebKit, AppKit and zlib come with the SDK.

**Windows:** Visual Studio 2022 with the "Desktop development with C++" workload, and CMake (the one Visual Studio
ships works). At configure time CMake downloads the WebView2 SDK (`Microsoft.Web.WebView2` 1.0.2903.40) from NuGet
into `build/webview2`; the loader and the CRT are linked statically, so the result is one `.exe`. Running it needs
the WebView2 Runtime (preinstalled on Windows 11).

**Nix:** `nix develop` gives a shell with the build inputs and Node for the tests; `nix build` builds the package.

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8 --target anoa
./build/anoa --version
```

Windows (Developer PowerShell):

```powershell
cmake -S . -B build
cmake --build build --config Release -j 4
build\Release\anoa.exe --version
```

The default build type is Release.

**Universal macOS binary** (x86_64 + arm64, what the release ships):

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES="x86_64;arm64"
cmake --build build -j
lipo -info build/anoa
```

The version is `kAppVersion` in `src/common.hpp`; the release workflow refuses a tag that disagrees with it, and
`flake.nix` carries the same number.

## Tests

The suites are Node scripts in `test/` that start `build/anoa` and drive it (Node 22; `ANOA_BIN=<path>` points
them at another binary).

```sh
cd test && npm ci
node transport.mjs                                       # agent transports + auth (macOS/Linux)
node --test --test-timeout=60000 agent_cli.test.mjs      # agent CLI
node --test --test-timeout=60000 v1compat.test.mjs       # v1 flags, --config, /render, terminal aliases
node --test --test-timeout=60000 cookies_import.test.mjs # cookies import / --import
npx vitest run                                           # MCP over HTTP, CLI/MCP parity
node mcp_stdio.mjs                                       # MCP over stdio
node phase3.mjs && node sweep.mjs                        # every command and tool: CLI, MCP stdio, MCP HTTP
node screencast.mjs && node viewer.mjs                   # CDP screencast; the /view viewer
node inspect.mjs && node remote.mjs                      # inspector data; banner, token, --bind, handoff
node parallel.mjs                                        # several tabs at once
node terminal.mjs                                        # `anoa terminal` through a pty (macOS/Linux)
node smoke.mjs && node playwright.mjs                    # Puppeteer / Playwright over CDP
```

`ANOA_HEADLESS=1` runs `smoke.mjs` and `playwright.mjs` headless; `ANOA_HEADLESS=0` runs `screencast.mjs` with a
window. On Linux without a display, the headless suites need nothing (anoa starts its own Xvfb); the windowed ones
run under `xvfb-run -a dbus-run-session -- …`. `.github/workflows/ci.yml` has the exact list per OS.

Unit tests (C++, no browser):

```sh
cmake --build build --target terminal-unit && ./build/terminal-unit   # terminal input parser, renderers (macOS/Linux)
cmake --build build --target import-unit && ./build/import-unit       # cookie decoders: Chrome, Firefox, Safari
```

Everything on Linux in a container (Ubuntu 24.04, WebKitGTK under Xvfb), from the repository root:

```sh
docker build -f test/linux.Dockerfile -t anoa-linux . && docker run --rm anoa-linux
```

Distribution checks: `test/install_test.sh` runs `scripts/install.sh` against a fake release,
`scripts/validate_homebrew_templates.sh` checks the cask template, and `test/container.local.Dockerfile` +
`test/container_e2e.sh` build and test the container image from a checkout.

## Releases

Pushing a tag `vX.Y.Z` runs `.github/workflows/release.yml`: a signed and notarized universal macOS binary, Linux
x86_64 and aarch64 (built on Ubuntu 22.04 for the oldest glibc), Windows x86_64, `SHA256SUMS`, the GitHub Release
and the Homebrew cask. `container.yml` then builds `ghcr.io/porcupine-md/anoa-browser` from the release tarball.
