# Continuous integration and releases

## Continuous integration

[`.github/workflows/ci.yml`](../.github/workflows/ci.yml) runs on every push
to `main`, every pull request, and on demand.

| Job | Runner | What it does |
| --- | --- | --- |
| macOS arm64 | `macos-26` | Clones vcpkg at `vcpkg.json`'s `builtin-baseline`, then configures, builds, and tests the `dev` and `sanitized` presets. |
| Linux x64 (experimental) | `ubuntu-24.04`, GCC 14 | Runs the same steps. Linux isn't a verified target yet, so this job can fail without failing the workflow. Make it required once it passes, and record the result in the [development baseline](DEVELOPMENT_BASELINE.md). |
| Package | `macos-26` | Builds `release`, stages `cmake --install`, checks the staged tree, and uploads the proposed tarball as a workflow artifact. It doesn't create a GitHub release. |

The CTest suite needs no network, models, or private files, so CI runs all of
it, with nothing skipped:

- The Ollama, Poppler, and Tesseract code paths use injected fake HTTP clients
  and command runners.
- The Apple Vision test checks only that an invalid language is rejected. It
  never recognizes an image, so it runs on any macOS runner.
- The `private_files_guard` test builds a throwaway Git repository and needs
  only `git`.

The formula benchmark and real-notebook runs need models and the main laptop,
so they stay manual (see [AGENTS.md](../AGENTS.md) and
[the formula benchmark](benchmarks/FORMULA_OCR.md)).

vcpkg stores built dependency packages in a `files` binary cache that
`actions/cache` keeps between runs. The cache key includes the runner OS,
architecture, compiler version, and a hash of `vcpkg.json`. vcpkg's own
package hashes decide what can be reused, so a stale cache costs only a
rebuild.

The GitHub runner's Xcode may be a different Apple Clang build than the
laptop's (see the [baseline](DEVELOPMENT_BASELINE.md)). The `Record toolchain`
step prints the versions used.

## Proposed release format

**A tarball made from `cmake --install`**, one per platform, named
`kc-VERSION-macos-arm64.tar.gz`, with a SHA-256 file beside it:

```text
kc-0.1.0-macos-arm64/
  bin/kc
  share/kc/migrations/001_initial.sql ... 011_blank_pages.sql
  README.md
```

It needs nothing beyond the executable. curl, OpenSSL, SQLite, and the other
libraries are linked statically. `otool -L` lists only system frameworks,
`libSystem`, `libc++`, and `libobjc`. A user unpacks it anywhere and puts its
`bin` on `PATH`, or copies it into a prefix such as `~/.local`.

A **Homebrew tap** can come later. Its formula would download this tarball
and check its SHA-256. Building from source in Homebrew would replace the
pinned vcpkg dependencies with Homebrew's, which is a separate dependency
baseline to verify.

To build the tarball locally, as the CI `package` job does:

```sh
cmake --preset release && cmake --build --preset release
cmake --install build/release --prefix out/kc-0.1.0-macos-arm64
cmake -DKC_EXE="$PWD/out/kc-0.1.0-macos-arm64/bin/kc" \
      -DKC_TEST_ROOT="$PWD/out/package-smoke-project" \
      -P tests/cmake/kc_init_test.cmake
tar -C out -czf out/kc-0.1.0-macos-arm64.tar.gz kc-0.1.0-macos-arm64
```

These steps were run on December 22, 2026 on the laptop in the
[baseline](DEVELOPMENT_BASELINE.md). The 4.9 MB tarball held `bin/kc`, all 11
migrations, and the README, and the installed binary passed the `kc init`
smoke test.

### Open before the first release

- **License.** The project has no license yet, so a published tarball would be
  all rights reserved. Choosing one is the owner's decision. Add `LICENSE` to
  the repository and to the tarball (a TODO in the `package` job).
- **Running `kc` from `PATH`.** The installed `kc` finds
  `share/kc/migrations` from `argv[0]`, so it works when run by its full path
  but not as a bare `kc` from `PATH`. The `feat/install-kc` branch is fixing
  migration discovery and adding the install step. Release only after it
  lands. This document doesn't change install paths.
- **Minimum macOS version.** A binary built on macOS 27.2 records
  `minos 27.2`, so it won't run on older macOS. Before publishing, choose a
  supported minimum, set `CMAKE_OSX_DEPLOYMENT_TARGET` for the release build,
  and check that Apple Vision handwriting OCR still works there.
- **Signing.** An unsigned, unnotarized download is quarantined by Gatekeeper.
  Either sign and notarize it, or document `xattr -d com.apple.quarantine`.
- **Version.** `vcpkg.json` and `CMakeLists.txt` both say `0.1.0`. Keep them
  in step, and tag releases `vVERSION`.
