# Engine contract

The app talks to the C++ libraries through two small doors. Both use JSON with
snake_case keys. The Swift side is `Sources/AppCore/Engine/`; the C++ side is
`libs/service/` and `apps/worker/`.

**Quick calls** load `libkc_service.dylib`:

```c
char* kc_service_call(const char* request_json);  // never throws, never null
void kc_service_free(char* response);
```

Request: `{"method": "...", "project": "/abs/path", "params": {...}}`.
Response: `{"ok": true, "result": {...}}` or
`{"ok": false, "error": {"code": "...", "message": "..."}}`. Messages are shown
to the user, so they follow the words in DESIGN.md. Codes: `missing_project`, `invalid_project`,
`needs_setup`, `not_found`, `changed` (what the user saw is out of date),
`conflict` (a file is in the way), `invalid_input`, `tool_missing`,
`model_unavailable`, `internal`.

**Long jobs** run `kc-worker <method>` with the same request on stdin. It writes one
JSON object per line to stdout and exits 0 if the job finished:

- `{"event":"progress","done":3,"total":58,"label":"Page 4"}` (`total` may be null)
- `{"event":"item", ...}` when something was finished and saved
- `{"event":"done","result":{...}}` or `{"event":"error","error":{...}}`, always last

Cancelling sends SIGTERM to the worker's process group. Anything already
reported as an item stays saved, and running the job again continues.

All image and file paths in responses are absolute.

## Quick calls

| Method | Params | Result |
| --- | --- | --- |
| `project.open` | `create` (bool) | Creates or migrates the project. `{status}` as below |
| `project.status` | | `ProjectStatus` |
| `project.health` | | `{checks:[{name, outcome, detail, hint}]}`; outcome is ok, warning, failed, or skipped |
| `project.settings` | | `{write_model, page_model, installed_models:[..], ollama_running}` |
| `project.save_settings` | `write_model`, `page_model` | same as above. Keeps every other key in kc.json |
| `project.release_models` | | `{}`. Asks Ollama to unload the two configured models, so their memory is free once work ends. Never fails because Ollama is off |
| `notes.import` | `paths`, `handwritten` | `{files:[{path, note_id, already_imported, looks_handwritten, error}]}` |
| `notes.pages` | `note_id` | `{note_id, version_id, name, pages:[Page]}` |
| `notes.save_page` | `note_id, page_number, page_id, expected_text_sha256, text` | `{page: Page}`. Marks it checked, or `blank` if the text is empty. `changed` if the page moved on |
| `notes.concepts` | `note_id` | `{found, stale, incomplete, version_id?, concepts:[Concept]}`, the saved result of the last find |
| `page.show` | `page_id` | `{page_id, note_id, note_name, page_number, image_path, text}`; also works for older revisions, for citations |
| `articles.new` | | `{articles:[NewArticle]}`, pending and approved |
| `articles.add` | `items:[{proposal_id, token}]` | `{results:[{proposal_id, added, article_id, error}]}`. Approves that exact token, then applies. One failure doesn't stop the rest |
| `articles.discard` | `proposal_id` | `{}` |
| `articles.read` | `article_id` | `{article_id, title, path, markdown, updated_at}` |
| `articles.search` | `query` | `{results:[{article_id, title, excerpt}]}` |
| `articles.history` | `article_id` | `{revisions:[{run_id, applied_at, current, restorable}]}` |
| `articles.restore_preview` | `run_id` | `{run_id, before, after, diff, token}` |
| `articles.restore` | `run_id, token` | `{}` |
| `vault.check` | | `{articles_checked, issues:[{severity, title, message, fix}]}` |
| `vault.reindex` | | `{reindexed, moved, skipped}` (counts) |

## Jobs

| Method | Params | Items | Result |
| --- | --- | --- | --- |
| `notes.read` | `note_id`, `retry_failed` | none; progress per page | `{pages, failed}` |
| `notes.suggest` | `note_id` | `{page_number, outcome, error}` | `{suggested, failed}` |
| `notes.find_concepts` | `note_id` | none; progress per window | `{concepts}` (count). Saves the list |
| `notes.write` | `note_id, version_id, titles` | `{title, outcome, proposal_id, error}` | `{written, failed}` |

`notes.suggest` manages its own review folder inside the project's cache, reusing a
folder the CLI exported when it still matches. Pages already suggested are kept.

`incomplete` means discovery skipped pending pages or failed to search a window.
Run discovery again after checking pages to refresh the list.

`notes.write` uses the pages in the saved concept list. A title that isn't in the list
is one the user typed: it must match usable page text. The note name alone is insufficient.

## Types

```
ProjectStatus {project_root, vault_path, needs_recovery,
  notes: [{note_id, name, kind, handwritten, was_read,
           pages: {total, ready, to_check, failed, blank},
           without_suggestion, concepts_found}],
  new_articles: [{proposal_id, title, is_update, created_at}],
  articles: [{article_id, title, path, updated_at}]}

Page {page_id, page_number, image_path?, text, text_sha256,
  state: "ready" | "to_check" | "checked" | "failed" | "blank",
  suggestion?: {text, whole_page_unchecked,
    flags: [{line, reasons: [string], read_as: [string]}]}}

Concept {title, pages: [int], action: "create" | "update" | "waiting", article_id?}

NewArticle {proposal_id, article_id?, title, is_update, created_at, token?,
  valid, problems: [string], file_in_the_way, path, markdown?, before?, diff,
  sources: [{page_id, note_name, page_number, quotes: [string]}]}
```

`flags[].line` is a one-based line of `suggestion.text`. `ready` pages came from
typed text and need no check; `checked` pages were confirmed by the user.
Article Markdown cites a source page as `[^PAGE_ID]`.
