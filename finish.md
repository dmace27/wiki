# Knowledge Compiler: remaining work for a shippable release

Reviewed: October 13, 2026
Repository revision: `02685f1` (`recoverable edits`)

## Current assessment

The first nine tasks from the previous report are complete in the current code. The source, migrations, new documentation, and commit history show implementation and regression coverage for the development baseline; independent source identities and revisions; safe concept identity and Markdown metadata; strict JSON contracts; extraction integrity; accumulated updates; exact proposal previews; and durable apply, restore, and recovery.

The project now has a substantial local CLI workflow. Its default update is additive, regeneration is explicit, approvals bind to an exact preview, and old source evidence is retained. A local model fixture exercises the CLI and HTTP boundary. This is meaningful implementation progress, but it does not establish that handwritten notes produce useful articles or that a new user can install and run a release.

The most recent recorded full verification is in the task-specific docs: the October 13 development and ASan/UBSan suites each passed 164/164 tests, and the release build and CLI smoke workflows passed. This review did not rerun tests. The recorded native verification target is macOS arm64 on local storage; real OCR/model quality, physical power loss, and cross-platform behavior are not established by those results.

A packaging blocker remains: `migration_directory()` in `apps/kc/main.cpp` resolves installed resources from `argv[0]`, then falls back to the build machine's source directory. A previous install probe showed that calling `kc` through `PATH` from another directory misses the installed migrations. A packaged binary without the source checkout can therefore fail to initialize a project.

## Completed: tasks 1–9

The previous P0 implementation work is recorded as complete. The new code and task-specific records cover:

- Clean development, sanitizer, and release build presets on the documented macOS arm64 baseline.
- Explicit source revisions, independent documents with identical basenames or bytes, partial import reporting, and migration of existing projects.
- Canonical concept identity, safe portable filenames, Unicode matching, and collision handling.
- Domain-neutral Markdown metadata, safe YAML rendering, consistent aliases, and escaped model prose.
- Strict shared schemas and semantic validation, including rejection of malformed numeric values.
- Retained-file/page integrity, path containment, current-page revisions, encoding validation, and concurrency boundaries.
- Additive updates that preserve approved material by default, with reviewed removals for explicit regeneration.
- Extraction acceptance/correction and exact rendered proposal previews tied to approval.
- Durable apply journaling, restart recovery, article history, restore previews, and conflict handling.

See [development baseline](docs/DEVELOPMENT_BASELINE.md), [source identity](docs/SOURCE_IDENTITY.md), [concept identity](docs/CONCEPT_IDENTITY.md), [Markdown metadata](docs/MARKDOWN_METADATA.md), [JSON contracts](docs/JSON_CONTRACTS.md), [extraction integrity](docs/EXTRACTION_INTEGRITY.md), [accumulated knowledge](docs/ACCUMULATED_KNOWLEDGE.md), [review experience](docs/REVIEW_EXPERIENCE.md), and [apply recovery](docs/APPLY_RECOVERY.md) for implementation decisions and regression evidence.

## Remaining tasks, in order

### 1. Prove the product on real notes — release gate

Automated coverage now includes deterministic end-to-end CLI flows. It does not establish OCR accuracy, model quality, source entailment, or usefulness for the primary Goodnotes/handwritten-note use case.

- [ ] Run the full workflow on a representative set of the user's real probability notes and Goodnotes PDF exports: import, extract, inspect/accept/correct, compile multiple concepts, review exact previews, approve, apply, search, and open citations in Obsidian.
- [ ] Separately exercise readable text PDFs, typed scans, mixed native/scanned documents, and Markdown from at least three unrelated subjects. Include automatic selection and explicitly curated evidence.
- [ ] Evaluate the actual local Ollama/Gemma configuration. Record model/runtime/version, machine and memory, latency, schema pass rate, valid citation rate, and human review usefulness. Test long documents and citations containing Unicode and mathematical notation.
- [ ] Measure OCR errors for prose and mathematical notation separately, and record how much correction is needed before compilation. Tesseract is a typed-text baseline; if it cannot handle the target handwriting, choose and integrate a suitable local OCR or vision adapter before claiming handwritten-note support.
- [ ] Click generated PDF citations in the installed Obsidian version. Record whether `#page=N` opens at the correct page and provide a documented fallback if it does not.
- [ ] Test a semester-sized corpus and record extraction/model time, peak memory, disk use, search usefulness, review effort, and failure recovery.
- [ ] Update `docs/TASK_3_VERIFICATION.md`. It still describes the August 11, 2026 49-test result and contains the original unmeasured handwriting and unconfirmed Obsidian checks. Replace stale test counts with the current recorded results, and keep deterministic correctness tests separate from human/model quality results.

**Done when:** a user can retrieve several useful concept articles grounded in their own notes, inspect the evidence, recognize their own understanding in the explanation, and navigate to the cited source page. Record failures and limitations; do not infer semantic support from a citation span alone.

### 2. Fix installed migration discovery and verify a relocatable install — release blocker

**Evidence:** `apps/kc/main.cpp::migration_directory()` builds the migration path from `absolute(argv[0])`. When a shell launches a PATH-resolved `kc`, `argv[0]` can be just `kc`; when run outside the source tree, the compiled-in development fallback is unavailable.

- [ ] Resolve the real executable/resource location on each supported OS, or package migrations in a location independent of the working directory and invocation spelling.
- [ ] Remove the release dependency on `KC_SOURCE_MIGRATIONS_DIR`; a missing installed migration bundle should produce an actionable error.
- [ ] Smoke-test `kc init` when launched through PATH, by absolute path, through a symlink, and from a different working directory. Verify every packaged migration is applied.
- [ ] Test install and relocation without the source checkout, vcpkg cache, build tree, or developer tools.
- [ ] Reject databases newer than the executable supports; detect missing or altered migration history and create a recoverable project backup before upgrades.

**Done when:** the installed binary initializes and upgrades a project regardless of how it was invoked or where the user is standing.

### 3. Add release CI for the platforms actually supported

The checked-in development baseline documents macOS arm64. Code has platform-specific branches, but the latest recorded verification does not establish Linux or Windows readiness; the recovery docs explicitly state that Windows article exchange is unsupported and not a release target.

- [ ] Add CI that bootstraps the pinned vcpkg manifest from a clean checkout, builds the release target, and runs the documented test/sanitizer checks on the advertised platform.
- [ ] Either keep v0.1 explicitly macOS arm64 only, or add and pass build, test, install, migration, file-replacement, subprocess, and recovery checks for each additional platform before advertising it.
- [ ] Keep the real local-model/OCR evaluation separate from deterministic pull-request CI. Do not require a model download or send source material to a remote service in normal CI.
- [ ] Add a release-artifact smoke check that verifies the binary and migrations together, including the invocation cases in task 2.

**Done when:** a clean CI run is a required release check and the supported-platform statement matches actual evidence.

### 4. Build and publish a usable release package

CMake has executable/migration install rules, but there is no complete versioned release archive or installer workflow.

- [ ] Produce versioned release artifacts containing the executable, migration files, required runtime libraries, checksums, license, and third-party notices.
- [ ] Decide whether Poppler, Tesseract and language data are bundled or installed separately. Document the exact supported PDF/OCR setup and model requirements; explain how model weights are obtained.
- [ ] Make the product version come from one source of truth and define release tags and changelog generation.
- [ ] Test a clean install, relocation, project initialization/upgrade, and uninstall while confirming user projects and vault content remain intact.
- [ ] Add signing/notarization if required by the chosen distribution channel.

**Done when:** someone who did not build the repository can install the release and complete the supported local workflow using the release instructions.

### 5. Finish first-run diagnostics and project discovery

`docs/CLI_CONTRACT.md` still advertises `kc doctor` and `kc status`. Those commands are not registered in `apps/kc/main.cpp`.

- [ ] Implement `kc doctor` to report configuration and migration state, project path safety/writability, SQLite/FTS availability, PDF/OCR tools and languages, local model availability, and interrupted recovery work.
- [ ] Implement `kc status` and source listing so a returning user can find source IDs and identify unextracted, unreviewed, failed, pending, and applied work without querying SQLite.
- [ ] Define stable JSON output and exit codes for these commands, and make argument errors/`--help`/`--version` match the CLI contract. The current parser catch path calls `app.exit(error)` and then returns 2 unconditionally; audit that behavior for help and version.
- [ ] Clarify whether `--quiet` suppresses progress only or all human-readable results, then apply that rule consistently.

**Done when:** a user can diagnose an incomplete setup and resume a project from the CLI alone, with outputs suitable for scripts.

### 6. Add explicit article/vault integrity checks and index rebuild

The writer keeps FTS in sync when it applies an article, but users can edit, move, or remove Markdown files in Obsidian between applications. There is no dedicated `check`, `reindex`, or deterministic vault-lint command.

- [ ] Add read-only integrity checks for missing/moved articles, stale managed content, malformed ownership markers, missing/corrupt copied sources, unresolved generated links, and inconsistent article/citation state.
- [ ] Add an explicit FTS rebuild from the current vault and define how manually edited aliases and user-authored text participate in search.
- [ ] Make repairs previewable and non-destructive; do not infer model changes or rewrite vault files during a check.
- [ ] Add tests for manual edit, rename, deletion, missing source copy, metadata change, and corrupted index state.

**Done when:** a user can detect out-of-band edits and restore search/state consistency without regenerating articles or silently replacing their work.

### 7. Add workload limits and bounded external processing

Current configuration bounds Ollama response size and request time, but the product has no documented source/page/context budget. PDF helper processes run synchronously and wait for completion without a configured deadline.

- [ ] Define and document practical source-size, page-count, render-size, and model-context limits for the first release. Keep evidence selection bounded and explain what was omitted before asking for approval.
- [ ] Add deadlines/cancellation and child-process cleanup for Poppler and OCR commands. A broken or stalled tool must not hang the CLI indefinitely.
- [ ] Distinguish a genuinely blank page from an OCR failure in extraction status and summaries.
- [ ] Provide actionable, privacy-safe diagnostics for missing local models, model timeouts, OCR failures, unsupported files, and exhausted limits.
- [ ] Verify Windows stdout handling and process argument behavior if Windows becomes a supported target.

**Done when:** a representative large notes bundle completes, stops at documented resource limits, and recovers cleanly after cancellation or adapter failure.

### 8. Complete the release, privacy, and contributor documentation

The user-facing README still primarily describes building from source. `PLANNING.md` contains the historical project conversation; API keys and a companion UI appear there but remain outside the current MVP.

- [ ] Write install-and-first-success instructions for each supported platform: configure Ollama/Gemma, initialize, import, extract, review, compile, preview/approve/apply, search, and open an Obsidian source citation.
- [ ] Document project backup/restore, migration upgrades, source identity/revisions, article update modes, recovery conflicts, supported encodings, OCR/model limitations, and troubleshooting.
- [ ] State clearly which model endpoint receives evidence. Local Ollama is the default, but configuration accepts an HTTP(S) base URL; product copy must not promise on-device processing when the user points at a remote host.
- [ ] Add a project license, dependency/redistribution notices, contribution guidance, a security-reporting path, and a changelog. Check licenses for any dependencies included in release packages.
- [ ] Reconcile the CLI contract and older verification documentation with the commands and results that actually ship. Mark `PLANNING.md` as historical product discussion, not a contract for deferred APIs/UI/semantic search.

**Done when:** a new user can install, use, back up, and recover the project from the published documentation, and all privacy/platform/product claims match measured behavior.

### 9. Pilot, tag, and prepare the portfolio demonstration

- [ ] Run the release candidate on the user's real notes and, if available, with a few consenting users. Track setup failures, missed concepts, incorrect claims/citations, destructive changes, and time spent reviewing/correcting.
- [ ] Resolve all data-loss, provenance, and install blockers before tagging v0.1. Publish known limitations and issue links.
- [ ] Prepare a redistributable demo corpus and sample vault covering unrelated subjects. Show an initial compilation and a later additive update that retains earlier learning.
- [ ] Record a short workflow demonstration and concise architecture notes explaining source ownership, citations, review boundaries, and crash recovery.
- [ ] Publish measured performance/quality results with corpus, hardware, and model/OCR versions. Do not claim adoption or handwriting accuracy without evidence.

**Done when:** a tagged, installable release has a reproducible demo, documented limitations, and evidence that it helps users revisit knowledge from their own notes.

## Explicitly outside the current MVP

These ideas remain deferred in `MVP.md` and `docs/ARCHITECTURE.md`; they should not block a useful local CLI release unless the product scope changes:

- Optional API-key LLM/OCR providers and hybrid processing.
- The loopback review/search UI or a custom reader/editor.
- Topic maps, bulk concept discovery, embeddings, semantic search, and automatic conflict detection.
- Watch mode, cloud synchronization, mobile clients, and a graph visualizer.

## Release acceptance checklist

- [ ] Real notes from several subjects produce useful source-grounded articles and updates.
- [ ] Handwritten/Goodnotes OCR limitations and correction effort are measured and documented.
- [ ] An installed, relocatable package can initialize and migrate a project from any working directory.
- [ ] Required CI passes for the platforms the release advertises.
- [ ] First-run diagnostics, source listing, vault integrity checks, and search maintenance are available or their omission is explicitly accepted for v0.1.
- [ ] Resource limits and external process failure behavior are documented and bounded.
- [ ] Installation, privacy, licensing, dependencies, backups, upgrades, and recovery are explained.
- [ ] A pilot finds no unresolved data-loss or provenance issue.
