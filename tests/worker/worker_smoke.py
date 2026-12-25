#!/usr/bin/env python3
"""Drive kc-worker and libkc_service the way the Mac app does.

Goes from adding files to an article in the vault, stopping each long job in
the middle and running it again. Poppler, Tesseract, and Ollama are fakes, so
the results are fixed. Uses only Python's standard library and disposable
projects.
"""

import argparse
import json
import os
from pathlib import Path
import signal
import stat
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

TITLES = ["Markov Chains", "Stationary Distribution", "Memoryless Property"]


class Model:
    """A fake Ollama. `hold_at` makes the nth chat request of a kind hang."""

    def __init__(self):
        self.calls = {"page": 0, "find": 0, "write": 0}
        self.hold = None  # (kind, nth call)
        self.held = threading.Event()
        self.release = threading.Event()

    def hold_at(self, kind, count):
        self.held.clear()
        self.release.clear()
        self.hold = (kind, self.calls[kind] + count)

    def answer(self, request):
        messages = request["messages"]
        system = messages[0]["content"]
        if any(message.get("images") for message in messages):
            kind = "page"
        elif "concept discovery stage" in system:
            kind = "find"
        else:
            kind = "write"
        self.calls[kind] += 1
        if self.hold == (kind, self.calls[kind]):
            self.hold = None
            self.held.set()
            self.release.wait(30)
        if kind == "page":
            return "Transcribed line 51\nand the rest"
        if kind == "find":
            return json.dumps({"concepts": [{"title": title, "pages": [1]} for title in TITLES]})
        user = messages[1]["content"]
        target = json.loads(user.split("Target:\n", 1)[1].split("\n\nEvidence excerpts:", 1)[0])
        return json.dumps({
            "schema_version": 1, "operation": target["operation"],
            "article": {"title": target["concept"], "slug": target["slug"], "aliases": []},
            "sections": [{"key": "working_explanation", "heading": "Explanation",
                          "blocks": [{"kind": "paragraph", "text": "The notes explain it.", "citations": [1]}]}],
            "related_concepts": []})


def make_handler(model):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, format_string, *args):
            pass

        def reply(self, document):
            body = json.dumps(document).encode()
            try:
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            except OSError:
                pass  # The worker was stopped while waiting.

        def do_GET(self):
            self.reply({"models": [{"name": "fake:latest", "details": {"family": "fake"}}]})

        def do_POST(self):
            request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            if self.path == "/api/chat":
                self.reply({"done": True, "message": {"content": model.answer(request)}})
            else:
                self.reply({})
    return Handler


def write_tools(folder: Path):
    """Fake programs: four pages, of which only the first has embedded text."""
    folder.mkdir()
    row = b"\0" + b"\xff" * 8
    chunk = lambda name, data: (struct.pack(">I", len(data)) + name + data
                                + struct.pack(">I", zlib.crc32(name + data)))
    (folder / "page.png").write_bytes(
        b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 8, 8, 8, 0, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(row * 8)) + chunk(b"IEND", b""))
    scripts = {
        "pdftoppm": f'for last; do :; done\nfor n in 1 2 3 4; do cp "{folder}/page.png" "$last-$n.png"; done\n',
        "pdftotext": 'for last; do :; done\n[ "$2" = 1 ] || exit 1\n'
                     'echo "This typed page explains conditional probability in full sentences." > "$last"\n',
        # Hangs on the third page while the file `hold` exists.
        "tesseract": f'case "$1" in *3.png) if [ -e "{folder}/hold" ]; then echo $$ > "{folder}/pid"; '
                     'exec sleep 60; fi;; esac\necho "First reading of $(basename "$1")" > "$2.txt"\n',
    }
    for name, body in scripts.items():
        (folder / name).write_text("#!/bin/sh\n" + body)
        (folder / name).chmod(0o700 | stat.S_IXUSR)


def wait_until(condition, what, seconds=20):
    deadline = time.monotonic() + seconds
    while not condition():
        assert time.monotonic() < deadline, f"timed out waiting until {what}"
        time.sleep(0.02)


def alive(pid):
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False


class App:
    def __init__(self, worker, service, project, environment):
        self.worker, self.service, self.project = worker, service, project
        self.environment = environment

    def request(self, method, params):
        return json.dumps({"method": method, "project": str(self.project), "params": params})

    def call(self, method, error=None, **params):
        result = subprocess.run([self.service], input=self.request(method, params), text=True,
                                capture_output=True, timeout=60, env=self.environment)
        assert result.returncode == 0, (method, result)
        response = json.loads(result.stdout)
        assert response["ok"] == (error is None), (method, response)
        if error:
            assert response["error"]["code"] == error, (method, response)
            return response["error"]
        return response["result"]

    def start(self, method, **params):
        process = subprocess.Popen([self.worker, method], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                   text=True, env=self.environment)
        process.stdin.write(self.request(method, params))
        process.stdin.close()
        return process

    def job(self, method, error=None, **params):
        """Run to the end; return the items and the final event."""
        process = self.start(method, **params)
        events = [json.loads(line) for line in process.stdout]
        status = process.wait(timeout=60)
        last = events[-1]
        assert [e["event"] for e in events[:-1] if e["event"] in ("done", "error")] == [], events
        assert last["event"] == ("error" if error else "done") and status == (1 if error else 0), (status, events)
        if error:
            assert last["error"]["code"] == error, last
        progress = [e for e in events if e["event"] == "progress"]
        if progress:
            assert progress[-1]["done"] == progress[-1]["total"], progress
        return [e for e in events if e["event"] == "item"], last

    def stop(self, process):
        """Stop a job like the app's Cancel button, and check it obeyed."""
        os.killpg(process.pid, signal.SIGTERM)
        process.communicate(timeout=20)
        assert process.returncode == -signal.SIGTERM, process.returncode


def run_smoke(app: App, model: Model, tools: Path, base_url: str, scratch: Path):
    app.call("project.status", error="invalid_project")
    status = app.call("project.open", create=True)["status"]
    assert status["notes"] == [] and not status["needs_recovery"], status
    config_path = app.project / "kc.json"
    config = json.loads(config_path.read_text())
    config["providers"]["llm"]["ollama"].update(base_url=base_url, model="fake", vision_model="fake")
    config["providers"]["ocr"]["default"] = "tesseract"
    config_path.write_text(json.dumps(config))
    assert app.call("project.settings") == {"write_model": "fake", "page_model": "fake",
                                            "installed_models": ["fake:latest"], "ollama_running": True}

    scan, typed = scratch / "Scan.pdf", scratch / "Chains.txt"
    scan.write_bytes(b"%PDF-1.4\nfixture\n%%EOF\n")
    typed.write_text("A Markov chain is memoryless. Its stationary distribution does not change.\n")
    files = app.call("notes.import", paths=[str(scan), str(typed)], handwritten=False)["files"]
    assert not any(f.get("error") for f in files), files
    scan_id, typed_id = (f["note_id"] for f in files)

    # Stop reading while a child program works on page 3. The child must stop too.
    (tools / "hold").touch()
    process = app.start("notes.read", note_id=scan_id, retry_failed=False)
    wait_until(lambda: (tools / "pid").exists() and (tools / "pid").read_text().strip(), "page 3 is read")
    child = int((tools / "pid").read_text())
    assert os.getpgid(process.pid) == process.pid == os.getpgid(child)
    app.stop(process)
    wait_until(lambda: not alive(child), "the child program stops")
    (tools / "hold").unlink()
    app.call("project.open", create=False)
    _, last = app.job("notes.read", note_id=scan_id, retry_failed=False)
    assert last["result"] == {"pages": 4, "failed": 0}, last
    app.job("notes.read", note_id=typed_id, retry_failed=False)
    pages = app.call("notes.pages", note_id=scan_id)["pages"]
    assert [p["state"] for p in pages] == ["ready", "to_check", "to_check", "to_check"], pages
    assert all(Path(p["image_path"]).is_file() for p in pages), pages

    # Stop transcribing at the second page. The first one stays.
    model.hold_at("page", 2)
    process = app.start("notes.suggest", note_id=scan_id)
    assert model.held.wait(20)
    app.stop(process)
    model.release.set()
    kept = [p["page_number"] for p in app.call("notes.pages", note_id=scan_id)["pages"] if p.get("suggestion")]
    assert kept == [2], kept
    folders = app.project / ".knowledge-compiler" / "app-review" / scan_id
    assert len(list(folders.iterdir())) == 1
    before = model.calls["page"]
    items, last = app.job("notes.suggest", note_id=scan_id)
    assert [i["page_number"] for i in items] == [3, 4] and model.calls["page"] == before + 2, items
    assert last["result"] == {"suggested": 2, "failed": 0}, last

    # Checking every page removes the app's own review folder.
    for page in app.call("notes.pages", note_id=scan_id)["pages"][1:]:
        assert any("51" in reason for flag in page["suggestion"]["flags"] for reason in flag["reasons"]), page
        arguments = dict(note_id=scan_id, page_number=page["page_number"], page_id=page["page_id"],
                         expected_text_sha256=page["text_sha256"], text=page["suggestion"]["text"])
        saved = app.call("notes.save_page", **arguments)["page"]
        assert saved["state"] == "checked" and not saved.get("suggestion"), saved
        app.call("notes.save_page", error="changed", **arguments)
    assert not folders.exists(), "folder left behind"

    # Stop writing at the second article. The first one stays.
    app.job("notes.find_concepts", note_id=typed_id)
    found = app.call("notes.concepts", note_id=typed_id)
    assert found["found"] and not found["stale"], found
    assert [(c["title"], c["action"]) for c in found["concepts"]] == [(t, "create") for t in TITLES], found
    model.hold_at("write", 2)
    writing = dict(note_id=typed_id, version_id=found["version_id"], titles=TITLES)
    process = app.start("notes.write", **writing)
    assert model.held.wait(20)
    app.stop(process)
    model.release.set()
    app.call("project.open", create=True)
    assert [a["title"] for a in app.call("articles.new")["articles"]] == TITLES[:1]
    items, last = app.job("notes.write", **writing)
    assert [i["outcome"] for i in items] == ["already_open", "proposed", "proposed"], items
    assert last["result"] == {"written": 2, "failed": 0}, last

    articles = app.call("articles.new")["articles"]
    assert all(a["valid"] and a["sources"][0]["note_name"] == "Chains" for a in articles), articles
    results = app.call("articles.add", items=[{"proposal_id": a["proposal_id"], "token": a["token"]}
                                              for a in articles])["results"]
    assert all(r["added"] for r in results), results
    assert all(Path(a["path"]).is_file() for a in articles)
    hits = app.call("articles.search", query="stationary")["results"]
    assert "Stationary Distribution" in [h["title"] for h in hits], hits
    assert app.call("vault.check")["issues"] == []

    # A worker must not outlive the app, however the app ends.
    model.hold_at("find", 1)
    launcher = ("import subprocess, sys, time\n"
                "p = subprocess.Popen(sys.argv[1:3], stdin=subprocess.PIPE)\n"
                "p.stdin.write(sys.argv[3].encode()); p.stdin.close()\n"
                "print(p.pid, flush=True); time.sleep(60)\n")
    parent = subprocess.Popen(
        [sys.executable, "-c", launcher, app.worker, "notes.find_concepts",
         app.request("notes.find_concepts", {"note_id": typed_id})],
        stdout=subprocess.PIPE, text=True, env=app.environment)
    # The worker shares this pipe, so its events may come before the PID.
    pid = next(int(line) for line in parent.stdout if line.strip().isdigit())
    assert model.held.wait(20) and alive(pid)
    parent.kill()
    parent.wait()
    parent.stdout.close()
    wait_until(lambda: not alive(pid), "the orphaned worker stops")
    model.release.set()

    # Without the model, a job ends with a clear error and nothing is lost.
    config["providers"]["llm"]["ollama"]["base_url"] = "http://127.0.0.1:9"
    config_path.write_text(json.dumps(config))
    app.job("notes.find_concepts", error="model_unavailable", note_id=typed_id)
    assert app.call("project.release_models") == {}
    assert app.call("notes.concepts", note_id=typed_id)["found"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--worker", required=True, type=Path)
    parser.add_argument("--service", required=True, type=Path, help="kc_service_call_helper")
    arguments = parser.parse_args()
    model = Model()
    server = ThreadingHTTPServer(("127.0.0.1", 0), make_handler(model))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        with tempfile.TemporaryDirectory() as temporary:
            scratch = Path(temporary).resolve()
            tools = scratch / "bin"
            write_tools(tools)
            environment = {**os.environ, "PATH": f"{tools}:/usr/bin:/bin"}
            app = App(str(arguments.worker.resolve()), str(arguments.service.resolve()),
                      scratch / "project", environment)
            run_smoke(app, model, tools, f"http://127.0.0.1:{server.server_port}", scratch)
    finally:
        model.release.set()
        server.shutdown()
    print("worker smoke test passed")


if __name__ == "__main__":
    main()
