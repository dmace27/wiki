#!/usr/bin/env python3
"""Check bulk concepts through the real CLI with a deterministic model server.

Covers `kc concepts --out`, `compile --concepts-file` and `--all-from`,
`proposal preview --all-pending --review-file`, `proposal approve --all-pending`,
and `apply --all-approved`, including a stale batch token, links between
articles compiled in one batch, safe retries, and a concept list made stale by
a new source revision. Uses only Python's
standard library, disposable projects, and no real Ollama service.
"""

import argparse
import json
from pathlib import Path
import subprocess
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

DISCOVERY = {"concepts": [
    {"title": "Markov Chains", "pages": [1]},
    {"title": "markov  chains", "pages": [1]},
    {"title": "Stationary Distribution", "pages": [1]},
    {"title": "Memoryless Property", "pages": [1]},
    {"title": "P(A|B)", "pages": [1]},
]}


class ModelHandler(BaseHTTPRequestHandler):
    """Answer discovery with a fixed list and compile with a cited proposal."""

    def log_message(self, format_string, *args):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert self.path == "/api/chat" and request["stream"] is False
        system, user = (message["content"] for message in request["messages"])
        if "concept discovery stage" in system:
            content = DISCOVERY
        else:
            target = json.loads(user.split("Target:\n", 1)[1].split("\n\nEvidence excerpts:", 1)[0])
            known = json.loads(user.split("Known articles:\n", 1)[1].split("\n\n", 1)[0])
            article = {"title": target["concept"], "slug": target["slug"], "aliases": []}
            content = {
                "schema_version": 1,
                "operation": target["operation"],
                "article": article,
                "sections": [{"key": "working_explanation", "heading": "Explanation",
                              "blocks": [{"kind": "paragraph", "text": "The notes explain it.",
                                          "citations": [1]}]}],
                # Relate to every known article, as a model choosing links would.
                "related_concepts": [{"title": entry["title"], "reason": "The notes connect them.",
                                      "citations": [1]} for entry in known],
            }
        body = json.dumps({"done": True, "message": {"content": json.dumps(content)}}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def run_smoke(executable: Path, project: Path, base_url: str):
    def invoke(*arguments, expected_status=0):
        command = [str(executable), "--project", str(project), "--json", *arguments]
        result = subprocess.run(command, capture_output=True, text=True, timeout=60)
        assert result.returncode == expected_status, (command, result.returncode, result.stdout, result.stderr)
        document = json.loads(result.stdout)
        assert document["ok"] == (expected_status == 0), document
        return document

    invoke("init")
    config_path = project / "kc.json"
    config = json.loads(config_path.read_text())
    config["providers"]["llm"]["ollama"]["base_url"] = base_url
    config_path.write_text(json.dumps(config))

    notes = project / "notes.txt"
    notes.write_text("A Markov chain is memoryless. Its stationary distribution does not change.\n")
    source_id = invoke("import", str(notes))["result"]["files"][0]["result"]["source_id"]
    invoke("extract", source_id)

    # Every command needs either an ID or its bulk mode.
    for arguments in (["compile"], ["proposal", "preview"], ["proposal", "approve"], ["apply"]):
        assert invoke(*arguments, expected_status=2)["error"]["code"] == "invalid_arguments"

    concept_file = project / "concepts.json"
    found = invoke("concepts", source_id, "--out", str(concept_file))["result"]
    titles = ["Markov Chains", "Stationary Distribution", "Memoryless Property"]
    assert [c["title"] for c in found["concepts"]] == titles, found
    assert [s["title"] for s in found["skipped"]] == ["P(A|B)"], found
    assert json.loads(concept_file.read_text()) == found
    # The list is never overwritten: it may hold the user's edits.
    assert invoke("concepts", source_id, "--out", str(concept_file),
                  expected_status=2)["error"]["code"] == "invalid_input"

    compiled = invoke("compile", "--concepts-file", str(concept_file))["result"]["concepts"]
    assert [c["outcome"] for c in compiled] == ["proposed"] * 3, compiled
    # Rerunning is safe: open proposals are skipped, and the model is not asked.
    rerun = invoke("compile", "--all-from", source_id)["result"]["concepts"]
    assert [c["outcome"] for c in rerun] == ["already_open"] * 3, rerun

    review_file = project / "review.md"
    batch = invoke("proposal", "preview", "--all-pending", "--review-file", str(review_file))["result"]
    assert len(batch["proposals"]) == 3 and not batch["excluded"], batch
    review = review_file.read_text()
    assert "# Pending proposals" in review and batch["batch_sha256"] in review
    # Concepts compiled later in the batch link to earlier ones still pending.
    stationary = next(p for p in batch["proposals"] if "Stationary" in p["destination"])
    assert "[[Markov Chains]]" in stationary["after"], stationary["after"]

    # A change after review (a reject) makes the token stale; nothing is approved.
    rejected = compiled[2]["proposal_id"]
    invoke("proposal", "reject", rejected)
    stale = invoke("proposal", "approve", "--all-pending", "--preview", batch["batch_sha256"],
                   expected_status=5)
    assert stale["error"]["code"] == "validation_failed", stale
    statuses = {p["proposal_id"]: p["status"] for p in invoke("proposal", "list")["result"]["proposals"]}
    assert statuses[compiled[0]["proposal_id"]] == "pending", statuses

    batch = invoke("proposal", "preview", "--all-pending")["result"]
    approved = invoke("proposal", "approve", "--all-pending", "--preview", batch["batch_sha256"])["result"]
    assert approved["proposal_ids"] == [compiled[0]["proposal_id"], compiled[1]["proposal_id"]], approved

    applied = invoke("apply", "--all-approved")["result"]["proposals"]
    assert [p["outcome"] for p in applied] == ["applied", "applied"], applied
    article = (project / applied[1]["vault_path"]).read_text()
    assert "[[Markov Chains]]" in article, article
    # Applying again is a no-op; applied proposals are no longer approved.
    assert invoke("apply", "--all-approved")["result"]["proposals"] == []

    # After apply, discovery reports the existing articles as updates.
    again = invoke("concepts", source_id)["result"]["concepts"]
    assert [c["action"] for c in again] == ["update", "update", "create"], again

    # A new revision makes the saved list stale: compile stops before any model
    # call and creates no proposal from the new version.
    revised = project / "notes-revised.txt"
    revised.write_text("Revised notes about the stationary distribution only.\n")
    invoke("import", "--source", source_id, str(revised))
    invoke("extract", source_id)
    before = invoke("proposal", "list")["result"]["proposals"]
    refused = invoke("compile", "--concepts-file", str(concept_file), expected_status=3)
    assert refused["error"]["code"] == "stale_concept_list", refused
    assert invoke("proposal", "list")["result"]["proposals"] == before


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--kc", required=True, type=Path)
    executable = parser.parse_args().kc.resolve()
    server = ThreadingHTTPServer(("127.0.0.1", 0), ModelHandler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        with tempfile.TemporaryDirectory() as temporary:
            run_smoke(executable, Path(temporary) / "project", f"http://127.0.0.1:{server.server_port}")
    finally:
        server.shutdown()
    print("bulk concepts smoke test passed")


if __name__ == "__main__":
    main()
