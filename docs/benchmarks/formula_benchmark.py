"""Prepare, recognize, and score the fixed handwritten formula benchmark."""

import argparse
from importlib.metadata import version
import json
import math
from pathlib import Path
import platform
import re
import subprocess
import sys
import tempfile
import time

from formula_ocr import (
    TOKEN, clean_crop, load_unimernet, recognize_vision, sha256, write_json,
)
from probability_ocr import edit_distance

SOURCE = Path(__file__).resolve().parent.parent / "formula_benchmarking"
MANIFEST = SOURCE / "manifest.json"
BENCHMARK_ID = "handwritten-formulas"
BENCHMARK_VERSION = 1
RUN_VERSION = 1
SCORING_VERSION = 1
IMAGE_INDEX = "images.json"
DIGEST = re.compile(r"[0-9a-f]{64}")

# This intentionally uses a narrower policy than the historical Goodnotes pilot.
SYMBOLS = {
    "−": "-", "∪": r"\cup", "∩": r"\cap", "∑": r"\sum",
    "×": r"\times", "⋅": r"\cdot", "·": r"\cdot", "÷": r"\div",
    "|": r"\mid", r"\vert": r"\mid",
    "α": r"\alpha", "β": r"\beta", "θ": r"\theta", "π": r"\pi",
    "ω": r"\omega", "Δ": r"\Delta", "′": "'",
    r"\dfrac": r"\frac", r"\tfrac": r"\frac",
}
LAYOUT = {
    r"\displaystyle", r"\textstyle", r"\scriptstyle", r"\scriptscriptstyle",
    r"\limits", r"\nolimits", r"\,", r"\!", r"\:", r"\;", r"\quad",
    r"\qquad", "\\ ",
}
MATH_WRAPPERS = (("$$", "$$"), ("$", "$"), (r"\(", r"\)"), (r"\[", r"\]"))
SCRIPT_DIGITS = (("^", "⁰¹²³⁴⁵⁶⁷⁸⁹"), ("_", "₀₁₂₃₄₅₆₇₈₉"))
SCRIPT_ATOM = re.compile(r"[a-zA-Z0-9]|\\(?:alpha|beta|theta|pi|omega|Delta)")


def formula_tokens(text):
    """Normalize a small set of glyph and layout variants, then tokenize."""
    text = text.strip()
    for left, right in MATH_WRAPPERS:
        if len(text) >= len(left) + len(right) and text.startswith(left) and text.endswith(right):
            text = text[len(left):-len(right)]
            break
    for marker, glyphs in SCRIPT_DIGITS:
        digits = str.maketrans(glyphs, "0123456789")
        text = re.sub(f"[{glyphs}]+", lambda match: marker + "{" + match[0].translate(digits) + "}", text)

    raw = TOKEN.findall(text)
    result = []
    for index, token in enumerate(raw):
        if token in LAYOUT:
            continue
        # Remove sizing only before explicit, visible delimiters. Keep
        # invisible delimiters and unrecognized constructs in the token stream.
        if token in (r"\left", r"\right", r"\middle") and index + 1 < len(raw):
            if raw[index + 1] in ("(", ")", "[", "]", "|", r"\{", r"\}", r"\vert", r"\mid", r"\|"):
                continue
        result.append(SYMBOLS.get(token, token))

    optional_braces = set()
    for index in range(len(result) - 3):
        marker, opening, atom, closing = result[index:index + 4]
        if (marker in ("^", "_") and opening == "{" and closing == "}"
                and SCRIPT_ATOM.fullmatch(atom)):
            optional_braces.update((index + 1, index + 3))
    return [token for index, token in enumerate(result) if index not in optional_braces]


def read_json(path):
    """Reject repeated keys instead of silently accepting a second result for an ID."""
    def unique_object(pairs):
        data = {}
        for key, value in pairs:
            if key in data:
                raise ValueError(f"Duplicate JSON key {key!r} in {path}")
            data[key] = value
        return data

    return json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique_object)


def require_object(value, context):
    if not isinstance(value, dict):
        raise ValueError(f"{context} must be a JSON object")
    return value


def key_entries(path):
    """Read numbered display-math entries from the supplied two-column TeX key."""
    source = path.read_text(encoding="utf-8")
    entry = re.compile(r"^\s*\\item\s+\$\\displaystyle\s+([^$]+)\$\s*$")
    counter = re.compile(r"^\s*\\setcounter\{enumi\}\{(\d+)\}\s*$")
    entries = {}
    number = 0
    for line in source.splitlines():
        if line.startswith(r"\begin{enumerate}"):
            number = 0
        elif match := counter.fullmatch(line):
            number = int(match[1])
        elif line.lstrip().startswith(r"\item"):
            match = entry.fullmatch(line)
            number += 1
            if not match or number in entries:
                raise ValueError(f"Invalid or duplicate TeX key entry {number}")
            entries[number] = match[1]
    return entries


def load_manifest():
    labels = read_json(MANIFEST)
    if (labels["benchmark_id"], labels["benchmark_version"]) != (BENCHMARK_ID, BENCHMARK_VERSION):
        raise ValueError("Unsupported handwritten benchmark version")
    for filename in ("handwritten.pdf", "formula_answer_key.tex"):
        if sha256(SOURCE / filename) != labels["source_sha256"][filename]:
            raise ValueError(f"Source hash mismatch for {filename}")

    entries = key_entries(SOURCE / "formula_answer_key.tex")
    numbers = list(range(1, 37))
    items = labels["items"]
    if labels["page_count"] != 1 or list(entries) != numbers or len(items) != len(numbers):
        raise ValueError("Expected one physical page, 36 handwritten items, and 36 ordered key entries")
    if sorted(item["key_entry"] for item in items) != numbers:
        raise ValueError("Manifest must map every numbered key entry exactly once")

    width, height = labels["render"]["size"]
    for number, item in zip(numbers, items, strict=True):
        item_id = f"hw-{number:02}"
        if item["id"] != item_id or item["printed_number"] != number or item["page"] != 1:
            raise ValueError(f"Wrong page, ID, or sheet order for {item_id}")
        if item["key_latex"] != entries[item["key_entry"]]:
            raise ValueError(f"TeX key entry mismatch for {item_id}")
        if (item["key_entry"] != number or item["reference_latex"] != item["key_latex"]
                or not item["scored"]) and not item.get("review_note"):
            raise ValueError(f"Missing mapping or transcription note for {item_id}")
        if type(item["scored"]) is not bool or not item["reference_latex"]:
            raise ValueError(f"Invalid reference or scoring flag for {item_id}")
        left, top, right, bottom = item["box"]
        if not (0 <= left < right <= width and 0 <= top < bottom <= height):
            raise ValueError(f"Invalid crop box for {item_id}")
        if not DIGEST.fullmatch(item["image_sha256"]):
            raise ValueError(f"Invalid canonical image hash for {item_id}")
    return labels


def identity():
    return {
        "benchmark_id": BENCHMARK_ID,
        "benchmark_version": BENCHMARK_VERSION,
        "manifest_sha256": sha256(MANIFEST),
    }


def expected_images(labels):
    return {item["id"]: item["image_sha256"] for item in labels["items"]}


def check_items(expected, actual, context):
    missing = sorted(set(expected) - set(actual))
    extra = sorted(set(actual) - set(expected))
    if missing or extra:
        raise ValueError(f"{context} item IDs differ (missing: {missing}; extra: {extra})")


def load_images(directory, labels):
    """Verify the inventory and the actual PNGs against checked-in fingerprints."""
    index = require_object(read_json(directory / IMAGE_INDEX), "Image index")
    if index.get("benchmark") != identity():
        raise ValueError("Prepared images have a different benchmark version or manifest")
    fingerprints = require_object(index.get("images"), "Image fingerprints")
    expected = expected_images(labels)
    check_items(expected, fingerprints, "Image index")
    check_items(expected, (path.stem for path in directory.glob("*.png")), "Image directory")
    for item_id, digest in expected.items():
        if fingerprints[item_id] != digest or sha256(directory / f"{item_id}.png") != digest:
            raise ValueError(f"Prepared image hash mismatch for {item_id}")
    return expected


def render_page(pdf, render, page_count, destination):
    info = subprocess.run(["pdfinfo", str(pdf)], capture_output=True, text=True, check=True)
    pages = re.search(r"^Pages:\s+(\d+)$", info.stdout, re.MULTILINE)
    if not pages or int(pages[1]) != page_count:
        raise ValueError(f"PDF must have {page_count} physical page")
    subprocess.run(
        ["pdftoppm", "-singlefile", "-png", "-r", str(render["dpi"]), str(pdf),
         str(destination.with_suffix(""))],
        check=True, capture_output=True,
    )


def render_crop(page, box, render, destination):
    """Remove the dark grid with the pilot transform, then fit the visible ink."""
    from PIL import ImageOps

    if list(page.size) != render["size"]:
        raise ValueError(f"Rendered page size {page.size} differs from canonical {render['size']}")
    ink = clean_crop(page, box, render["size"])
    inverted = ImageOps.invert(ink)
    bounds = inverted.getbbox()
    if bounds is None:
        raise ValueError(f"No formula ink in crop {box}")
    crop = ImageOps.expand(ink.crop(bounds), border=render["padding"], fill=255)
    crop.save(destination, compress_level=0)


def prepare(args):
    from PIL import Image, __version__ as pillow_version

    labels = load_manifest()
    with tempfile.TemporaryDirectory() as temporary:
        scratch = Path(temporary)
        rendered = scratch / "page.png"
        render_page(SOURCE / "handwritten.pdf", labels["render"], labels["page_count"], rendered)
        with Image.open(rendered) as page:
            for item in labels["items"]:
                output = scratch / f"{item['id']}.png"
                render_crop(page, item["box"], labels["render"], output)
                if sha256(output) != item["image_sha256"]:
                    raise ValueError(
                        f"Generated image hash mismatch for {item['id']}. "
                        "Use the rendering setup documented in FORMULA_OCR.md."
                    )
        renderer = subprocess.run(["pdftoppm", "-v"], capture_output=True, text=True, check=True)
        args.output.mkdir(parents=True)
        for item_id in expected_images(labels):
            image = f"{item_id}.png"
            (args.output / image).write_bytes((scratch / image).read_bytes())
        write_json(args.output / IMAGE_INDEX, {
            "benchmark": identity(),
            "images": expected_images(labels),
            "generation": {
                "poppler": renderer.stderr.splitlines()[0],
                "pillow": pillow_version,
                "platform": platform.platform(),
            },
        })


def recognize(args):
    if not all(value.strip() for value in (args.engine, args.engine_version, args.preprocessing)):
        raise ValueError("Engine, engine version, and preprocessing must be nonempty")
    if args.timeout <= 0:
        raise ValueError("--timeout must be positive")
    labels = load_manifest()
    images = load_images(args.prepared, labels)
    if args.output.exists():
        raise ValueError(f"Run output already exists: {args.output}")

    started = time.perf_counter()
    config = {}
    if args.model:
        recognizer = load_unimernet(args.model)
        config = {
            "checkpoint_sha256": sha256(args.model / "unimernet_tiny.pth"),
            "unimernet": version("unimernet"),
            "torch": version("torch"),
            "device": "cpu",
            "threads": 4,
        }
    elif args.vision:
        driver = args.vision.resolve(strict=True)
        config = {"driver_sha256": sha256(driver)}

        def recognizer(path):
            return recognize_vision(driver, path)
    else:
        if not args.command:
            raise ValueError("--command needs an executable and optional arguments")
        config = {"command": args.command, "per_image_timeout_seconds": args.timeout}

        def recognizer(path):
            # One invocation per image. Pass paths as arguments without a shell.
            return subprocess.run(
                [*args.command, str(path)], capture_output=True, encoding="utf-8",
                check=True, timeout=args.timeout,
            ).stdout
    setup_seconds = time.perf_counter() - started

    observations = {}
    for item_id, digest in images.items():
        path = args.prepared / f"{item_id}.png"
        started = time.perf_counter()
        raw = recognizer(path.resolve())
        elapsed = time.perf_counter() - started
        if sha256(path) != digest:
            raise ValueError(f"Recognizer input changed for {item_id}")
        observations[item_id] = {"image_sha256": digest, "text": raw, "seconds": elapsed}
    # Also catch a change to any image made during recognition of a different item.
    load_images(args.prepared, labels)
    write_json(args.output, {
        "run_schema_version": RUN_VERSION,
        "benchmark": identity(),
        "metadata": {
            "engine": args.engine,
            "engine_version": args.engine_version,
            "preprocessing": args.preprocessing,
            "environment": {
                "system": platform.platform(),
                "python": platform.python_version(),
                "details": args.environment,
            },
            "config": config,
            "setup_seconds": setup_seconds,
        },
        "items": observations,
    })


def valid_duration(value):
    return type(value) in (int, float) and 0 <= value < math.inf


def score_run(labels, images, run):
    require_object(run, "Run")
    if type(run.get("run_schema_version")) is not int or run["run_schema_version"] != RUN_VERSION:
        raise ValueError("Unsupported recognizer run schema version")
    if run.get("benchmark") != identity():
        raise ValueError("Run has a different benchmark version or manifest")

    observations = require_object(run.get("items"), "Run items")
    check_items(images, observations, "Run")
    metadata = require_object(run.get("metadata"), "Run metadata")
    for name in ("engine", "engine_version", "preprocessing"):
        if not isinstance(metadata.get(name), str) or not metadata[name].strip():
            raise ValueError(f"Run metadata requires a nonempty {name}")
    if not isinstance(metadata.get("environment"), dict) or not metadata["environment"]:
        raise ValueError("Run metadata requires environment details")
    if not valid_duration(metadata.get("setup_seconds")):
        raise ValueError("Run metadata requires nonnegative setup_seconds")

    scores = {}
    excluded = {}
    for item in labels["items"]:
        item_id = item["id"]
        observed = require_object(observations[item_id], f"Run item {item_id}")
        if observed.get("image_sha256") != images[item_id]:
            raise ValueError(f"Run image hash mismatch for {item_id}")
        if not isinstance(observed.get("text"), str) or not valid_duration(observed.get("seconds")):
            raise ValueError(f"Run item {item_id} requires raw text and nonnegative seconds")
        if not item["scored"]:
            excluded[item_id] = item["review_note"]
            continue
        expected = formula_tokens(item["reference_latex"])
        actual = formula_tokens(observed["text"])
        edits = edit_distance(expected, actual)
        scores[item_id] = {
            "exact": edits == 0,
            "token_edits": edits,
            "reference_tokens": len(expected),
            "token_edit_rate": edits / len(expected),
        }

    exact = sum(row["exact"] for row in scores.values())
    edits = sum(row["token_edits"] for row in scores.values())
    reference_tokens = sum(row["reference_tokens"] for row in scores.values())
    return {
        "benchmark": identity(),
        "scoring_version": SCORING_VERSION,
        "metadata": metadata,
        "summary": {
            "total_items": len(images),
            "scored_items": len(scores),
            "exact_matches": exact,
            "exact_match_rate": exact / len(scores),
            "token_edits": edits,
            "reference_tokens": reference_tokens,
            "token_edit_rate": edits / reference_tokens,
            "recognition_seconds": sum(row["seconds"] for row in observations.values()),
        },
        "items": scores,
        "excluded_items": excluded,
    }


def score(args):
    labels = load_manifest()
    images = load_images(args.prepared, labels)
    report = score_run(labels, images, read_json(args.run))
    report["run_sha256"] = sha256(args.run)
    print(json.dumps(report, indent=2, ensure_ascii=False, allow_nan=False))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="subcommand", required=True)
    preparation = commands.add_parser("prepare", help="generate and verify the canonical formula crops")
    preparation.add_argument("--output", type=Path, required=True)
    preparation.set_defaults(action=prepare)

    inference = commands.add_parser("recognize", help="record one engine run with raw text and provenance")
    inference.add_argument("--prepared", type=Path, required=True)
    inference.add_argument("--output", type=Path, required=True)
    inference.add_argument("--engine", required=True)
    inference.add_argument("--engine-version", required=True)
    inference.add_argument("--preprocessing", required=True)
    inference.add_argument("--environment", action="append", default=[])
    inference.add_argument("--timeout", type=int, default=60, help="seconds per external command")
    adapter = inference.add_mutually_exclusive_group(required=True)
    adapter.add_argument("--model", type=Path, help="local UniMERNet Tiny model directory")
    adapter.add_argument("--vision", type=Path, help="local Apple Vision driver executable")
    adapter.add_argument("--command", nargs=argparse.REMAINDER,
                         help="external UTF-8 stdout recognizer, followed by its arguments (must go last)")
    inference.set_defaults(action=recognize)

    report = commands.add_parser("score", help="validate and score one run as JSON")
    report.add_argument("--prepared", type=Path, required=True)
    report.add_argument("run", type=Path)
    report.set_defaults(action=score)

    args = parser.parse_args()
    try:
        args.action(args)
    except subprocess.CalledProcessError as error:
        stderr = error.stderr
        if isinstance(stderr, bytes):
            stderr = stderr.decode("utf-8", errors="replace")
        parser.exit(2, f"error: {error}\n{stderr or ''}")
    except (ValueError, KeyError, TypeError, OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        parser.exit(2, f"error: {error}\n")


if __name__ == "__main__":
    main()
