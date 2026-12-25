# Architecture
## Technical decision

Build the compiler as a **C++23 and CMake** application. This supports a
native, cross-platform compiler core and is appropriate for a portfolio-focused
systems project. C++ does not make local-model inference or OCR substantially
faster; those stages dominate latency. The architecture therefore prioritizes
reliable integration, source provenance, and a stable local data model.

There are two front ends over the same libraries and project files: the `kc` CLI
and a native Mac app in `apps/mac`. The app replaced an earlier plan for a local
web UI: the user wanted a real app, and one without a server or web view uses
less memory beside a local model. It checks pages and approves articles. It is
not a general note editor; Obsidian is.

## Stack

| Concern | Choice | Notes |
| --- | --- | --- |
| Language | C++23 | Use RAII, value types, `std::expected`-style errors, and no raw owning pointers. |
| Build | CMake + vcpkg manifest mode | Pin dependencies and use CMake presets for development and release. |
| CLI | CLI11 | Provides `kc import`, `kc extract`, `kc compile`, and related commands. |
| Database | SQLite + FTS5 | One project-local state file; enable foreign keys and WAL mode. |
| JSON | nlohmann/json | Parse and serialize validated data contracts. |
| PDF | Poppler adapter | Extract text and render page images. |
| OCR | Tesseract adapter | Local typed-scan baseline; handwriting support remains replaceable. |
| Local model | Ollama-compatible HTTP adapter | Initial local Gemma route; isolates model management from the compiler. |
| Optional API model | `LanguageModel` adapter | Deferred; credentials come only from environment variables or OS keychain. |
| Mac app | SwiftUI, over `libs/service` | Quick calls load a C++ library; long jobs run in the `kc-worker` helper process. See [the engine contract](../apps/mac/ENGINE.md) and [design spec](../apps/mac/DESIGN.md). |

## System flow

```mermaid
flowchart LR
  A["PDF, Markdown, or text notes"] --> B["Import and hash"]
  B --> C["Extraction: text, render, OCR"]
  C --> D["SQLite page records"]
  T["Requested concept title"] --> E["Generic concept compiler"]
  D --> K["Concept discovery (kc concepts)"]
  K -->|"curated concept list"| E
  D --> E
  E --> J["Local LLM structured proposal"]
  J --> F["Schema, identity, and citation validation"]
  F --> G["User review and approval"]
  G --> H["Obsidian Markdown vault"]
  H --> I["SQLite FTS article search"]
```

## Project layout

```text
knowledge-compiler/
├── CMakeLists.txt
├── CMakePresets.json
├── vcpkg.json
├── apps/
│   └── kc/                         # CLI executable entry point
├── libs/
│   ├── domain/                     # Source, Page, Citation, Proposal, Article types
│   ├── storage/                    # SQLite connection, repositories, migrations, FTS
│   ├── import/                     # Hashing and source registration
│   ├── extraction/                 # PDF text, rendering, and OCR interfaces
│   ├── models/                     # Local/API model adapters and response validation
│   ├── compiler/                   # Page selection and proposal generation
│   ├── review/                     # Extraction correction and proposal review
│   ├── vault/                      # Markdown rendering and atomic writes
│   ├── search/                     # Concept/title/body search
│   └── service/                    # JSON calls and jobs for the Mac app
├── migrations/
├── tests/
│   ├── unit/
│   ├── integration/
│   └── fixtures/
├── docs/
├── sources/                        # Project-local immutable originals
├── vault/                          # Obsidian-compatible output
└── .knowledge-compiler/
    ├── state.sqlite
    ├── pages/                      # Rendered source-page images
    ├── backups/                    # Pre-apply article backups
    └── logs/
```

## Required interfaces

The domain layer owns all types. Infrastructure adapters implement these
interfaces and must not change Markdown or database contracts.

```cpp
class SourceImporter;
class Extractor;
class OcrProvider;
class LanguageModel;
class ProposalValidator;
class ReviewService;
class VaultWriter;
class SearchIndex;
```

Bulk concept discovery asks the same `LanguageModel` to list the concepts a
window of reviewed pages covers. The compiler merges those titles by concept
identity and compiles each one separately; see [bulk concepts](BULK_CONCEPTS.md).

`LanguageModel` receives an arbitrary requested concept title plus selected,
page-referenced text and returns a JSON proposal conforming to
[Data contracts](DATA_CONTRACTS.md). The compiler owns deterministic concept
identity and evidence selection; the model never receives a filesystem-writing
capability.

## Security and ownership rules

- Use project-relative paths only in JSON and SQLite.
- Keep original imported files immutable after import. A changed file creates a
  new source version. New imports always create distinct source IDs; revisions
  require an explicit source ID. Hash deduplication shares retained bytes without
  merging logical identities (see [source identity rules](SOURCE_IDENTITY.md)).
- Never store API keys in project files, SQLite, proposals, or logs.
- Redact authorization headers and secrets from diagnostics.
- Use temporary files plus atomic rename when applying a Markdown change.
- Back up the previous article before applying an approved proposal.
- Do not mutate Markdown outside compiler managed-section markers.

## Explicitly deferred

Semantic embeddings, automatic semantic reconciliation,
filesystem watch mode, a graph visualizer, cloud synchronization, broad API
support, conflict detection, and a full custom note editor are not MVP work.
