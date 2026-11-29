"""Compare local math and text recognizers on identical Goodnotes crops."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import time

from probability_ocr import edit_distance

REGIONS = Path(__file__).with_name("probability_formula_regions.json")
TOKEN = re.compile(r"\\[a-zA-Z]+|\\(?:[^\s]| )|[^\s]")
EQUIVALENTS = {
    "∪": r"\cup", "∩": r"\cap", "∑": r"\sum", "Σ": r"\sum",
    "|": r"\mid", r"\vert": r"\mid", r"\lvert": r"\mid",
    "−": "-", "·": r"\cdot", "⋅": r"\cdot", "×": r"\cdot",
    r"\times": r"\cdot", "…": r"\ldots", r"\dots": r"\ldots",
    r"\cdots": r"\ldots", r"\dfrac": r"\frac", r"\tfrac": r"\frac",
}
FORMATTING = {
    "$", r"\(", r"\)", r"\[", r"\]", r"\left", r"\right",
    r"\displaystyle", r"\limits", r"\nolimits", r"\,", r"\!", r"\:", r"\;", r"\quad", r"\qquad",
    "\\ ",
}
SCRIPTS = (
    ("^", "⁰¹²³⁴⁵⁶⁷⁸⁹ᶜⁱᵏⁿ", "0123456789cikn"),
    ("_", "₀₁₂₃₄₅₆₇₈₉ᵢₖₙ", "0123456789ikn"),
)


def tokens(text):
    """Normalize visual equivalents, preserving operators and LaTeX structure."""
    for marker, glyphs, ascii_chars in SCRIPTS:
        table = str.maketrans(glyphs, ascii_chars)
        text = re.sub(f"[{glyphs}]+",
                      lambda match: marker + "{" + match[0].translate(table) + "}",
                      text)
    # Treat typeset and plain words alike in the labeled P(match) arguments.
    text = re.sub(r"\\(?:text|mathrm|operatorname)\s*\{([A-Za-z\s]+)\}", r"\1", text)
    text = re.sub(r"\.\s*\.\s*\.", r"\\ldots ", text)
    result = [EQUIVALENTS.get(token, token) for token in TOKEN.findall(text)
              if token not in FORMATTING]
    # Optional braces on one-token script arguments have the same meaning.
    for index in range(len(result) - 1, -1, -1):
        if (result[index] in ("^", "_") and index + 3 < len(result)
                and result[index + 1] == "{" and result[index + 3] == "}"
                and result[index + 2] not in ("{", "}")):
            result[index + 1:index + 4] = [result[index + 2]]
    return result


def contains(sequence, part):
    """Match a contiguous sequence of tokens, including command boundaries."""
    return any(sequence[index:index + len(part)] == part for index in range(len(sequence)))


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8"))


def write_json(path, obj):
    with path.open("x", encoding="utf-8") as output:
        json.dump(obj, output, indent=2, ensure_ascii=False)
        output.write("\n")


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def clean_crop(page, box, coordinate_size, *, thicken=False):
    """Isolate ink on these dark Goodnotes pages and put it on white."""
    from PIL import ImageChops, ImageFilter, ImageOps

    if not (0 <= box[0] < box[2] <= coordinate_size[0]
            and 0 <= box[1] < box[3] <= coordinate_size[1]):
        raise ValueError(f"Invalid crop coordinates {box}")
    width, height = page.size
    ref_width, ref_height = coordinate_size
    bounds = tuple(round(value * scale) for value, scale in
                   zip(box, (width / ref_width, height / ref_height) * 2, strict=True))
    red, green, blue = page.crop(bounds).convert("RGB").split()
    # Use the strongest channel so blue ink survives. The gray grid and paper
    # stay below 95 on these pages. Keep edge intensities above that cutoff.
    ink = ImageChops.lighter(ImageChops.lighter(red, green), blue)
    gray = ink.point([255 - min(255, max(0, value - 95) * 4) for value in range(256)])
    if thicken:
        gray = gray.filter(ImageFilter.MinFilter(3))
    return ImageOps.expand(gray, border=12, fill=255)


def crop(args):
    from PIL import Image

    labels = read_json(REGIONS)
    run = read_json(args.extraction / "run.json")
    if run["pdf_sha256"] != labels["pdf_sha256"]:
        raise ValueError("Crop coordinates require the original Goodnotes PDF")
    args.output.mkdir(parents=True)
    for region in labels["regions"]:
        row = run["pages"][str(region["page"])]
        page_path = args.extraction / "project" / row["image_path"]
        if sha256(page_path) != row["image_sha256"]:
            raise ValueError(f"Retained image hash mismatch on page {region['page']}")
        with Image.open(page_path) as page:
            clean_crop(page, region["box"], labels["coordinate_size"],
                       thicken=args.thicken).save(args.output / f"{region['id']}.png")


def load_unimernet(directory):
    """Load only local model files and return a single-image LaTeX recognizer."""
    directory = directory.resolve(strict=True)
    os.environ["HF_HUB_OFFLINE"] = "1"
    os.environ["HF_DATASETS_OFFLINE"] = "1"
    os.environ["TRANSFORMERS_OFFLINE"] = "1"
    os.environ["HF_HUB_DISABLE_TELEMETRY"] = "1"
    os.environ["NO_ALBUMENTATIONS_UPDATE"] = "1"

    from PIL import Image
    import torch
    from omegaconf import OmegaConf
    from unimernet.models.unimernet.unimernet import UniMERModel
    from unimernet.processors.formula_processor import FormulaImageEvalProcessor

    torch.set_num_threads(4)
    model = UniMERModel(
        model_name=None,
        model_config=OmegaConf.create({"model_name": str(directory), "max_seq_len": 256}),
        tokenizer_name=None,
        tokenizer_config=OmegaConf.create({"path": str(directory)}),
    )
    weights = torch.load(directory / "unimernet_tiny.pth", weights_only=True, map_location="cpu")
    model.load_state_dict(weights["model"], strict=True)
    model.eval()
    processor = FormulaImageEvalProcessor(image_size=[192, 672])

    @torch.inference_mode()
    def recognize_image(path):
        with Image.open(path) as image:
            pixels = processor(image).unsqueeze(0)
        prediction = model.generate({"image": pixels}, do_sample=False)
        return prediction["pred_str"][0]

    return recognize_image


def recognize_vision(executable, path):
    result = subprocess.run([str(executable), str(path)], capture_output=True,
                            text=True, timeout=60)
    if result.returncode == 3:
        return ""
    if result.returncode:
        raise RuntimeError(f"Apple Vision failed on {path.name}: {result.stderr.strip()}")
    return result.stdout


def recognize(args):
    images = sorted(args.crops.glob("*.png"))
    if not images:
        raise ValueError("The input directory must contain one PNG per formula or condition")
    started = time.perf_counter()
    if args.engine == "unimernet":
        recognizer = load_unimernet(args.model)
    else:
        def recognizer(path):
            return recognize_vision(args.vision.resolve(), path)
    setup_seconds = time.perf_counter() - started
    observations = {}
    for image in images:
        digest = sha256(image)
        started = time.perf_counter()
        result = recognizer(image).strip()
        observations[image.stem] = {
            "image_sha256": digest,
            "text": result,
            "seconds": round(time.perf_counter() - started, 4),
        }
    write_json(args.output, {"engine": args.engine, "setup_seconds": round(setup_seconds, 4),
                             "regions": observations})


def score_run(labels, run):
    scores = {}
    for region in labels:
        region_id = region["id"]
        observed = run["regions"][region_id]
        expected = tokens(region["latex"])
        condition = region.get("condition", False)
        # The page 14 inline condition crop includes a prose comma.
        text = observed["text"].rstrip().removesuffix(",") if condition else observed["text"]
        actual = tokens(text)
        misses = [name for name, alternatives in region["checks"].items()
                  if not any(contains(actual, tokens(part)) for part in alternatives)]
        scores[region_id] = {
            **observed,
            "condition": condition,
            "exact": expected == actual,
            "token_edits": edit_distance(expected, actual),
            "reference_tokens": len(expected),
            "failed_checks": misses,
            "checks": len(region["checks"]),
        }
    formulas = [row for row in scores.values() if not row["condition"]]
    conditions = [row for row in scores.values() if row["condition"]]
    return {
        "exact_formulas": sum(row["exact"] for row in formulas),
        "formulas": len(formulas),
        "exact_conditions": sum(row["exact"] for row in conditions),
        "conditions": len(conditions),
        "formula_token_edits": sum(row["token_edits"] for row in formulas),
        "formula_reference_tokens": sum(row["reference_tokens"] for row in formulas),
        "failed_checks": sum(len(row["failed_checks"]) for row in scores.values()),
        "checks": sum(row["checks"] for row in scores.values()),
        "setup_seconds": run["setup_seconds"],
        "recognition_seconds": round(sum(row["seconds"] for row in scores.values()), 4),
        "regions": scores,
    }


def compare(labels, runs):
    required = {region["id"] for region in labels}
    fingerprints = None
    results = {}
    for run in runs:
        if run["engine"] in results or run["regions"].keys() != required:
            raise ValueError("Each engine must supply exactly the labeled crop IDs")
        images = {key: value["image_sha256"] for key, value in run["regions"].items()}
        if fingerprints is not None and images != fingerprints:
            raise ValueError("Engines must recognize identical crops")
        fingerprints = images
        results[run["engine"]] = score_run(labels, run)
    return results


def score(args):
    print(json.dumps(compare(read_json(REGIONS)["regions"],
                             [read_json(path) for path in args.runs]),
                     indent=2, ensure_ascii=False))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    crops = commands.add_parser("crop", help="prepare crops from a retained OCR pilot project")
    crops.add_argument("--extraction", required=True, type=Path)
    crops.add_argument("--output", required=True, type=Path)
    crops.add_argument("--thicken", action="store_true", help="expand thin strokes by one pixel")
    crops.set_defaults(action=crop)
    inference = commands.add_parser("recognize", help="write raw, unreviewed drafts for a PNG directory")
    inference.add_argument("--crops", required=True, type=Path)
    inference.add_argument("--output", required=True, type=Path)
    engine = inference.add_mutually_exclusive_group(required=True)
    engine.add_argument("--model", type=Path, help="local UniMERNet Tiny model directory")
    engine.add_argument("--vision", type=Path, help="local Apple Vision driver executable")
    inference.set_defaults(action=recognize)
    report = commands.add_parser("score", help="score runs on the labeled Goodnotes crops")
    report.add_argument("runs", type=Path, nargs="+")
    report.set_defaults(action=score)
    args = parser.parse_args()
    if args.command == "recognize":
        args.engine = "unimernet" if args.model else "apple-vision"
    args.action(args)


if __name__ == "__main__":
    main()
