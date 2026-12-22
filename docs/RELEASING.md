# Continuous integration and releases

## Continuous integration

[`.github/workflows/ci.yml`](../.github/workflows/ci.yml) runs on every push
to `main`, every pull request, and on demand.

| Job | Runner | What it does |
| --- | --- | --- |
| macOS arm64 | `macos-26` | Clones vcpkg at `vcpkg.json`'s `builtin-baseline`, then configures, builds, and tests the `dev` and `sanitized` presets. |
| Linux x64 (experimental) | `ubuntu-24.04`, GCC 14 | Runs the same steps. Linux isn't a verified target yet, so this job can fail without failing the workflow. Make it required once it passes, and record the result in the [development baseline](DEVELOPMENT_BASELINE.md). |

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

## Releases

There are no packaged releases. `kc` is built and used on the owner's own Mac,
so a download for other people, and what it would need (a license, a minimum
macOS version, code signing), is out of scope. To run `kc` from any folder,
use the install step from `feat/install-kc` instead of a release.
