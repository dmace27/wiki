"""Run local OCR on the four original Goodnotes pages and score reviewed regions."""

import argparse
import hashlib
import json
from pathlib import Path
import platform
import re
import sqlite3
import subprocess
import time

PAGES = (2, 6, 14, 16)

# Reviewed excerpts from the original pilot. The formula spellings preserve
# the reviewed transcription's operators, notation, and subscripts.
PROSE = {
    2: "An event A is a subset of the sample space S. We say A occurred if the outcome of S is in A.",
    6: "There are k people in a room. Assume each person's birthday is equally likely to be any of the 365 days of the year, and that people's birthdays are independent. What is the probability 2 people in the room have the same birthday?",
    14: "How should we update our beliefs based on evidence we gathered?",
    16: "By applying the previous theorem, we can generalize to n intersections.",
}
FORMULAS = {
    2: ("(A ∪ B)ᶜ = Aᶜ ∩ Bᶜ", "(A ∩ B)ᶜ = Aᶜ ∪ Bᶜ"),
    6: ("P(no matches) = [365 × 364 × 363 × … × (365 − k + 1)] / 365^k",
        "P(match) = 1 − [365 × 364 × 363 × … × (365 − k + 1)] / 365^k"),
    14: ("P(A|B) = P(A ∩ B) / P(B)",),
    16: ("P(A|B) = P(B|A)P(A) / P(B)", "P(B) = Σᵢ P(B|Aᵢ)P(Aᵢ)"),
}
# These are occurrence-level checks in manually aligned OCR regions. Include
# operands where needed so another symbol on the same line cannot pass.
OPERATORS = {
    2: (("first union", "A∪B"), ("first intersection", "Aᶜ∩Bᶜ"),
        ("second intersection", "A∩B"), ("second union", "Aᶜ∪Bᶜ")),
    6: (("complement subtraction", r"=1[−-]"), ("product endpoint subtraction", r"365[−-][kK]\+1")),
    14: (("positive denominator condition", ">0"), ("conditional bar", r"A\|B"),
         ("joint event intersection", "A∩B")),
    16: (("reversed conditional bar", r"B\|A"), ("Bayes denominator", r"P\(B\)"),
         ("partition positivity condition", ">0"), ("total probability summation", "[Σ∑]")),
}


def extract(args):
    """Keep the scratch project and raw text so every score can be audited."""
    args.output.mkdir(parents=True)
    project = args.output / "project"
    command = [str(args.kc.resolve()), "--project", str(project), "--json"]

    def kc(*parameters, allowed=(0,)):
        result = subprocess.run([*command, *parameters], text=True,
                                capture_output=True, check=False)
        if result.returncode not in allowed:
            raise RuntimeError(result.stdout or result.stderr)
        return json.loads(result.stdout)

    kc("init")
    config_path = project / "kc.json"
    config = json.loads(config_path.read_text(encoding="utf-8"))
    config["providers"]["ocr"].update(default=args.provider, language=args.language)
    config_path.write_text(json.dumps(config, indent=2), encoding="utf-8")
    source = kc("import", str(args.pdf.resolve()))["result"]["files"][0]["result"]["source_id"]
    flags = [part for page in PAGES for part in ("--ocr-page", str(page))]
    started = time.monotonic()
    # The rest of this particular PDF also has suspect embedded text. Gate
    # those pages so the scratch project is safe to use for review drills.
    result = kc("extract", source, "--require-review", *flags, allowed=(0, 4))
    seconds = round(time.monotonic() - started, 2)
    state = project / config["paths"]["state"]
    with sqlite3.connect(state) as database:
        database.row_factory = sqlite3.Row
        rows = database.execute(
            "SELECT page_number, image_path, image_sha256, text, text_status, "
            "extraction_method, force_ocr FROM source_pages WHERE is_current = 1"
        ).fetchall()
        run = database.execute(
            "SELECT run_id, ocr_provider, status, error_message FROM extraction_runs"
        ).fetchone()
    if run is None or run["ocr_provider"] != args.provider:
        raise RuntimeError(f"Extraction did not run the selected provider: {result}")
    pages = {row["page_number"]: dict(row) for row in rows if row["page_number"] in PAGES}
    if tuple(sorted(pages)) != PAGES:
        raise RuntimeError(f"Extraction did not retain all four pilot pages: {result}")
    for page, row in pages.items():
        if (not row["force_ocr"] or row["extraction_method"] != "ocr"
                or row["text_status"] not in ("ocr_unreviewed", "failed", "blank")):
            raise RuntimeError(f"Unexpected method or review status for page {page}")
        (args.output / f"page-{page:02}.txt").write_text(row.pop("text"), encoding="utf-8")
    summary = {
        "pdf_sha256": hashlib.sha256(args.pdf.read_bytes()).hexdigest(),
        "system": platform.platform(),
        "language": args.language,
        "extraction_seconds": seconds,
        "source_id": source,
        "run": dict(run),
        "pages": pages,
    }
    (args.output / "run.json").write_text(json.dumps(summary, indent=2) + "\n",
                                          encoding="utf-8")


def edit_distance(expected, actual):
    """Compute Levenshtein distance using one row of working storage."""
    previous = list(range(len(actual) + 1))
    for index, reference in enumerate(expected, 1):
        current = [index]
        for column, observed in enumerate(actual, 1):
            current.append(min(current[-1] + 1, previous[column] + 1,
                               previous[column - 1] + (reference != observed)))
        previous = current
    return previous[-1]


def normalized_prose(text):
    return " ".join(re.findall(r"[a-z0-9]+", text.lower()))


def without_whitespace(text):
    return re.sub(r"\s+", "", text)


def aligned_text(lines, bounds):
    """Select an annotated inclusive line range, with one-based numbering."""
    if bounds is None:
        return ""
    start, end = bounds
    if not 1 <= start <= end <= len(lines):
        raise ValueError(f"Alignment {bounds} exceeds {len(lines)} output lines")
    return "\n".join(lines[start - 1:end])


def score(args):
    run = json.loads((args.output / "run.json").read_text(encoding="utf-8"))
    # Alignments depend on line breaks in this run. Recheck them visually if
    # the OCR engine, OS, or rendering changes.
    alignment = json.loads(args.alignment.read_text(encoding="utf-8"))
    results = {}
    for page in PAGES:
        key = str(page)
        raw = (args.output / f"page-{page:02}.txt").read_text(encoding="utf-8")
        timing = args.output / f"correction-{page:02}.json"
        seconds = (json.loads(timing.read_text(encoding="utf-8"))["seconds"]
                   if timing.exists() else None)
        if run["pages"][key]["text_status"] in ("failed", "blank"):
            results[key] = {"status": run["pages"][key]["text_status"],
                            "correction_seconds": seconds}
            continue
        region = alignment[key]
        lines = raw.splitlines()
        expected = normalized_prose(PROSE[page])
        actual = normalized_prose(aligned_text(lines, region["prose"]))
        operator_regions = region["operators"]
        checks = OPERATORS[page]
        results[key] = {
            "prose_edits": edit_distance(expected, actual),
            "prose_characters": len(expected),
            "exact_formulas": sum(without_whitespace(formula) in without_whitespace(raw)
                                  for formula in FORMULAS[page]),
            "sampled_formulas": len(FORMULAS[page]),
            "operator_errors": [
                label for (label, expression), bounds in zip(checks, operator_regions, strict=True)
                if not re.search(expression, without_whitespace(aligned_text(lines, bounds)))
            ],
            "operator_checks": len(checks),
            "correction_seconds": seconds,
        }
    print(json.dumps(results, indent=2, ensure_ascii=False))


def correct(args):
    """Time one interactive review in the scratch project from image open to submit."""
    run = json.loads((args.output / "run.json").read_text(encoding="utf-8"))
    page = args.page
    correction = args.output / f"corrected-{page:02}.txt"
    timing = args.output / f"correction-{page:02}.json"
    if timing.exists():
        raise ValueError("This run already has a correction time for that page")
    raw = (args.output / f"page-{page:02}.txt").read_bytes()
    correction.write_bytes(raw)
    command = [
        str(args.kc.resolve()), "--project", str(args.output / "project"),
        "review", "extraction", run["source_id"], "--page", str(page),
    ]
    input("Press Enter when ready to open the image and start timing. ")
    started = time.monotonic()
    subprocess.run([*command, "--open-image"], check=True)
    subprocess.run([args.editor, str(correction)], check=True)
    if input("Submit this visually verified text? [y/N] ").strip().lower() != "y":
        return
    action = ["--accept"] if correction.read_bytes() == raw else ["--text-file", str(correction)]
    subprocess.run([*command, *action], check=True)
    timing.write_text(json.dumps({"page": page, "seconds": round(time.monotonic() - started, 2)})
                      + "\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    run = commands.add_parser("extract")
    run.add_argument("--kc", required=True, type=Path)
    run.add_argument("--pdf", required=True, type=Path)
    run.add_argument("--output", required=True, type=Path)
    run.add_argument("--provider", choices=("apple-vision", "tesseract"), required=True)
    run.add_argument("--language", default="eng")
    run.set_defaults(action=extract)
    report = commands.add_parser("score")
    report.add_argument("--output", required=True, type=Path)
    report.add_argument("--alignment", required=True, type=Path)
    report.set_defaults(action=score)
    review = commands.add_parser("correct")
    review.add_argument("--output", required=True, type=Path)
    review.add_argument("--kc", required=True, type=Path)
    review.add_argument("--page", choices=PAGES, required=True, type=int)
    review.add_argument("--editor", default="nano")
    review.set_defaults(action=correct)
    args = parser.parse_args()
    args.action(args)


if __name__ == "__main__":
    main()
