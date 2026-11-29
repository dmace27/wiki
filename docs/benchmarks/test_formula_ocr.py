"""Deterministic checks for the crop benchmark, without OCR or model weights."""

from argparse import Namespace
import json
from pathlib import Path
import tempfile
import unittest

from formula_ocr import REGIONS, clean_crop, compare, crop, read_json, sha256, tokens
from probability_ocr import FORMULAS, OPERATORS


class FormulaScoreTest(unittest.TestCase):
    def test_visual_equivalents(self):
        self.assertEqual(tokens(r"$\left(A\ \cup B\right)^{c}$"), tokens("(A∪B)ᶜ"))
        self.assertEqual(tokens(r"P(B\mid A_i)"), tokens("P(B|Aᵢ)"))
        self.assertEqual(tokens(r"P(\text{no matches})=1-\dfrac{365\cdot364\ldots}{365^k}"),
                         tokens("P(no matches)=1−\\frac{365×364...}{365ᵏ}"))

    def test_critical_distinctions(self):
        for expected, observed in (
            (r"A\cup B", r"A\cap B"),
            (r"P(A\mid B)", "P(AIB)"),
            ("P(B)>0", "P(B)>O"),
            ("P(A_i)>0", "P(A)>0"),
            ("365^k", "365K"),
            (r"\frac{P(A)}{P(B)}", "P(A)\nP(B)"),
            (r"\sum_{i=1}^n", r"\sum_{i=0}^n"),
        ):
            with self.subTest(observed=observed):
                self.assertNotEqual(tokens(expected), tokens(observed))

    def test_missing_and_wrong_operators_count_as_errors(self):
        labels = [
            {"id": "formula", "latex": r"A\cup B", "checks": {"union": [r"\cup"]}},
            {"id": "condition", "latex": "P(B)>0", "condition": True,
             "checks": {"positivity": ["P(B)>0"]}},
        ]
        run = {"engine": "test", "setup_seconds": 0, "regions": {
            "formula": {"image_sha256": "1", "text": r"A\cupdot B", "seconds": 0.125},
            "condition": {"image_sha256": "2", "text": "", "seconds": 0.25},
        }}
        score = compare(labels, [run])["test"]
        self.assertEqual(score["exact_formulas"], 0)
        self.assertEqual(score["exact_conditions"], 0)
        self.assertEqual(score["formula_token_edits"], 1)
        self.assertEqual(score["formula_reference_tokens"], 3)
        self.assertEqual(score["failed_checks"], 2)
        self.assertEqual(score["recognition_seconds"], 0.375)

    def test_reject_missing_or_different_crops(self):
        labels = [{"id": "formula", "latex": "A", "checks": {}}]
        run = {"engine": "first", "setup_seconds": 0, "regions": {
            "formula": {"image_sha256": "first-image", "text": "A", "seconds": 0},
        }}
        with self.assertRaisesRegex(ValueError, "labeled crop IDs"):
            compare(labels, [dict(run, regions={})])
        with self.assertRaisesRegex(ValueError, "identical crops"):
            compare(labels, [run, dict(run, engine="second", regions={
                "formula": dict(run["regions"]["formula"], image_sha256="second-image"),
            })])

    def test_labels_cover_the_existing_pilot(self):
        regions = read_json(REGIONS)["regions"]
        for page, formulas in FORMULAS.items():
            with self.subTest(page=page):
                page_regions = [region for region in regions if region["page"] == page]
                self.assertEqual(sum(not region.get("condition") for region in page_regions),
                                 len(formulas))
                self.assertCountEqual([check for region in page_regions for check in region["checks"]],
                                      [label for label, _ in OPERATORS[page]])


class FormulaCropTest(unittest.TestCase):
    def test_crop_keeps_source_and_blue_ink(self):
        from PIL import Image

        with tempfile.TemporaryDirectory() as temp:
            scratch = Path(temp)
            project = scratch / "project"
            project.mkdir()
            labels = read_json(REGIONS)
            page = Image.new("RGB", tuple(labels["coordinate_size"]), (51, 51, 51))
            page.putpixel((58, 779), (60, 120, 210))  # Blue ink inside 02-union.
            page.putpixel((59, 779), (82, 82, 82))     # Gray grid next to it.
            image = project / "page.png"
            page.save(image)
            digest = sha256(image)
            (scratch / "run.json").write_text(json.dumps({
                "pdf_sha256": labels["pdf_sha256"],
                "pages": {str(region["page"]): {"image_path": "page.png", "image_sha256": digest}
                          for region in labels["regions"]},
            }), encoding="utf-8")
            output = scratch / "crops"
            crop(Namespace(extraction=scratch, output=output, thicken=False))
            self.assertEqual(len(list(output.glob("*.png"))), len(labels["regions"]))
            self.assertEqual(sha256(image), digest)
            with Image.open(output / "02-union.png") as result:
                self.assertEqual(result.getpixel((13, 13)), 0)
                self.assertEqual(result.getpixel((14, 13)), 255)
            region = next(region for region in labels["regions"] if region["id"] == "02-union")
            thicker = clean_crop(page, region["box"], labels["coordinate_size"], thicken=True)
            self.assertEqual(thicker.getpixel((14, 13)), 0)
            image.write_bytes(b"changed page")
            with self.assertRaisesRegex(ValueError, "image hash mismatch"):
                crop(Namespace(extraction=scratch, output=scratch / "tampered", thicken=False))


if __name__ == "__main__":
    unittest.main()
