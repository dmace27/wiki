# Reproducible development baseline

Verified December 22, 2026 at repository revision `4c88ed5` plus the
CI/release documentation changes on `chore/ci-release-docs`. Every value
below was measured on that day by running the tool. The first baseline,
verified October 12, 2026 at `34b3557` on macOS 26.6.2, is in Git history.

## Selected target and tools

The supported development target is native **macOS / arm64**, using vcpkg's
`arm64-osx` triplet and Apple Clang with its matching libc++. Intel macOS,
Linux, and Windows require separate verification before joining the supported
target list. The source contains platform branches, and CI runs an
experimental Linux job (see [releasing](RELEASING.md)), but neither
establishes a working baseline on those platforms.

| Component | Measured value | How it was measured |
| --- | --- | --- |
| Host | Apple M5 Pro, 48 GB, arm64 | `sysctl machdep.cpu.brand_string hw.memsize`, `uname -m` |
| macOS | 27.2.1 (build `26B131`) | `sw_vers` |
| Command Line Tools package | `27.2.0.0.1792721180` | `pkgutil --pkg-info=com.apple.pkg.CLTools_Executables` |
| Compiler | Apple Clang 21.0.0 (`clang-2100.4.1.1`), `/usr/bin/c++` | `c++ --version`, `CMAKE_CXX_COMPILER` |
| SDK | macOS 27.2, from `/Library/Developer/CommandLineTools` | `xcrun --show-sdk-version`, `xcode-select -p` |
| C++ language mode | `gnu++23` | `compile_commands.json` |
| CMake | 4.4.0 (Homebrew); project and presets require 3.25 or newer | `cmake --version` |
| Ninja | 1.13.2 (Homebrew); documented requirement is 1.11 or newer | `ninja --version` |
| Git | 2.54.0 | `git --version` |
| vcpkg Git revision | `d015e31e90838a4c9dfa3eed45979bc70d9357fc` (committed 2026-05-25), equal to `vcpkg.json`'s `builtin-baseline` | `git -C "$VCPKG_ROOT" rev-parse HEAD` |
| vcpkg executable | `2026-04-08-e0612b42ce44e55a0e630f2ee9d3c533a63d8bc1` | `"$VCPKG_ROOT/vcpkg" version` |

The compiler, SDK, and Command Line Tools changed since October
(`clang-2100.1.1.101`, SDK 26.5). CMake, Ninja, Git, and both vcpkg pins did
not. Keep the compiler, standard library, and SDK consistent across
configurations. After a compiler or SDK update, reconfigure each preset so
vcpkg can rebuild dependencies for the new compiler ABI. This procedure
reproduces dependency versions and build/test commands. It doesn't promise
byte-identical binaries across SDK versions or source locations.

## Dependency setup

Follow the complete bootstrap and build commands in the root
[README](../README.md). The vcpkg checkout is a full Git clone at
`$HOME/.local/share/knowledge-compiler/vcpkg`, checked out at the manifest's
`builtin-baseline` and bootstrapped with `-disableMetrics`. That checkout pins
the bootstrap tool release (`2026-04-08`) as well as the port definitions.

`VCPKG_INSTALLED_DIR` is set by every preset to `$VCPKG_ROOT/installed-kc`.
This verification reused that persistent installation rather than rebuilding
it from source (the October baseline did the source-only rebuild with
`VCPKG_BINARY_SOURCES=clear`). The versions below come from its
`vcpkg/status` file, which also records each package's compiler ABI hash.

| Manifest dependency | Resolved version / port revision | Selected features |
| --- | --- | --- |
| CLI11 | 2.6.2 | core |
| curl | 8.20.0#1 | core, non-http, ssl, openssl |
| json-schema-validator | 2.4.0 | core |
| libpng | 1.6.58 | core |
| nlohmann-json | 3.12.0#2 | core |
| sqlite3 | 3.53.1#2 | core, fts5, json1 |
| utf8proc | 2.11.3 | core |
| yaml-cpp | 0.9.0#1 | core |
| Catch2 | 3.15.0 | core |
| OpenSSL (curl dependency) | 3.6.2 | core |
| zlib (curl and libpng dependency) | 1.3.2 | core |

The remaining three of the 14 installed packages are vcpkg build helpers:
`vcpkg-cmake` at `2024-04-23`, `vcpkg-cmake-config` at `2024-05-23`, and
`vcpkg-cmake-get-vars` at `2025-05-29`.

## Clean verification

The worktree had no `build/` directory, so each preset configured into a new,
empty build tree with `cmake --preset <name>` and built with
`cmake --build --preset <name>`. No `CMAKE_PREFIX_PATH` override was used, and
`CURL_DIR` resolved to the persistent vcpkg installation. Each run was the only
build or test on the machine, as [AGENTS.md](../AGENTS.md) requires.

| Preset | Configuration | Result |
| --- | --- | --- |
| `dev` | Debug, `BUILD_TESTING=ON` | Build passed with 0 warnings; **204/204 tests passed** in 84 s. |
| `sanitized` | Debug, `BUILD_TESTING=ON`, ASan/UBSan, warnings-as-errors | Build passed with 0 warnings; **204/204 tests passed** in 109 s, with no sanitizer reports. |
| `release` | Release, `BUILD_TESTING=OFF` | Build passed with 0 warnings. The `cmake --install` tree passed the `kc init` smoke check. |

The sanitizer compile commands contain `-Werror`,
`-fsanitize=address,undefined`, and `-fno-omit-frame-pointer`. Project targets
are instrumented. The shared vcpkg dependency installation uses its normal
Debug and Release flags. The deterministic suite does not need Ollama,
Poppler, Tesseract, Apple Vision recognition, or private notes, which is what
lets [CI](RELEASING.md) run it unchanged.

Release intentionally contains no CTest tests or test executables. Its smoke
check runs the existing black-box initialization test, which checks JSON
success, configuration and database creation, and a second idempotent
invocation, against the installed binary:

```bash
cmake --install build/release --prefix out/kc-stage
cmake \
  -DKC_EXE="$PWD/out/kc-stage/bin/kc" \
  -DKC_TEST_ROOT="$PWD/out/kc-stage-smoke-project" \
  -P tests/cmake/kc_init_test.cmake
```

The install tree holds `bin/kc` and all 11 SQL migrations under
`share/kc/migrations`. The release executable is Mach-O arm64 with
`minos 27.2`. `otool -L` lists only macOS frameworks (Vision, Foundation,
SystemConfiguration, CoreFoundation, CoreServices), `libSystem`, `libc++`, and
`libobjc`. curl, OpenSSL, and SQLite are linked from the manifest's static
libraries, without a system curl or vcpkg dylib dependency.

## Warning investigation

**ICU:** The baseline's SQLite port config invokes an optional ICU search for
every static library installation, regardless of the `unicode` feature.
That feature is absent from the manifest and installed feature list; the
SQLite target links Threads and `m`, with no ICU targets. The project therefore
sets `CMAKE_DISABLE_FIND_PACKAGE_ICU` while importing its dependencies. FTS5
remains enabled and is exercised by the search tests. Adding ICU-backed Unicode
behavior requires an intentional feature/contract change.

**Duplicate libraries:** CMake's older archive ordering repeated `kc_import`
and `kc_storage` after their dependents, producing Apple linker warnings.
The root build now selects CMP0156 `NEW` when available, and CMP0179 `NEW` when
available, before `project()` loads vcpkg. This ordering matters because the
vcpkg target-creation functions capture the active CMake policies. The final
link lines contain each archive once on the verified toolchain. Configuration
and build logs for all three final presets contain neither the ICU discovery
message nor compiler/linker warnings. On CMake 3.25–3.28 the older, valid archive
ordering can still produce duplicate-library warnings.

**curl selection:** `find_package(CURL CONFIG REQUIRED)` now requires the pinned
manifest package. Previously, stale verification caches selected the macOS SDK
curl. The fresh caches resolve `CURL_DIR` to the persistent vcpkg installation,
and the imported target supplies OpenSSL, zlib, and system-framework link
dependencies.

Reference behavior is documented in [vcpkg manifest mode](https://learn.microsoft.com/en-us/vcpkg/concepts/manifest-mode),
[CMake preset schema 6](https://cmake.org/cmake/help/v4.0/release/3.25.html),
[CMP0156](https://cmake.org/cmake/help/latest/policy/CMP0156.html), and
[CMP0179](https://cmake.org/cmake/help/latest/policy/CMP0179.html).
