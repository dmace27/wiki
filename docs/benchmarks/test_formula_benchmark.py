"""Regression tests for the fixed handwritten dataset, independent of model weights."""

from argparse import Namespace
from copy import deepcopy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import formula_benchmark as benchmark
from formula_ocr import sha256, write_json


class HandwrittenDatasetTest(unittest.TestCase):
    def test_reviewed_mapping_and_transcriptions(self):
        labels = benchmark.load_manifest()
        items = {item["id"]: item for item in labels["items"]}
        entries = benchmark.key_entries(benchmark.SOURCE / "formula_answer_key.tex")
        self.assertEqual(labels["page_count"], 1)
        self.assertEqual(len(items), 36)
        for item in items.values():
            self.assertEqual(item["page"], 1)
            self.assertEqual(item["key_latex"], entries[item["key_entry"]])
        self.assertEqual(
            {item["printed_number"]: item["key_entry"] for item in items.values()
             if item["printed_number"] != item["key_entry"]},
            {12: 13, 13: 12},
        )
        self.assertIn(r"\tan^{-1}", items["hw-12"]["reference_latex"])
        self.assertIn(r"\sin^{-1}", items["hw-13"]["reference_latex"])
        self.assertTrue(items["hw-07"]["scored"])
        self.assertIn(r"=-\sin", items["hw-07"]["key_latex"])
        self.assertIn(r"=\sin", items["hw-07"]["reference_latex"])
        self.assertEqual([item["id"] for item in items.values() if not item["scored"]], ["hw-16"])

    def test_manifest_rejects_wrong_key_reference(self):
        labels = benchmark.load_manifest()
        labels["items"][0]["key_latex"] = "changed"
        with tempfile.TemporaryDirectory() as scratch:
            altered = Path(scratch) / "manifest.json"
            write_json(altered, labels)
            with patch.object(benchmark, "MANIFEST", altered):
                with self.assertRaisesRegex(ValueError, "TeX key entry mismatch for hw-01"):
                    benchmark.load_manifest()

    def test_prepare_reproduces_all_images_and_detects_tampering(self):
        labels = benchmark.load_manifest()
        with tempfile.TemporaryDirectory() as scratch:
            first, second = (Path(scratch) / name for name in ("first", "second"))
            for directory in (first, second):
                benchmark.prepare(Namespace(output=directory))
                self.assertEqual(benchmark.load_images(directory, labels),
                                 benchmark.expected_images(labels))
            for item in labels["items"]:
                filename = f"{item['id']}.png"
                self.assertEqual((first / filename).read_bytes(), (second / filename).read_bytes())
            (second / "hw-01.png").write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "Prepared image hash mismatch for hw-01"):
                benchmark.load_images(second, labels)

    def test_external_engine_and_score_cli(self):
        with tempfile.TemporaryDirectory() as scratch:
            images, run = (Path(scratch) / name for name in ("images", "run.json"))
            benchmark.prepare(Namespace(output=images))
            launcher = [sys.executable, benchmark.__file__]
            subprocess.run([
                *launcher, "recognize", "--prepared", str(images), "--output", str(run),
                "--engine", "test", "--engine-version", "1", "--preprocessing", "none",
                "--command", sys.executable, "-c",
                "import sys; from pathlib import Path; print(Path(sys.argv[1]).stem)",
            ], check=True, capture_output=True)
            self.assertEqual(benchmark.read_json(run)["items"]["hw-01"]["text"], "hw-01\n")
            result = subprocess.run([*launcher, "score", "--prepared", str(images), str(run)],
                                    check=True, capture_output=True)
            report = json.loads(result.stdout)
            self.assertEqual(report["run_sha256"], sha256(run))
            self.assertEqual(report["summary"]["scored_items"], 35)


class HandwrittenScoringTest(unittest.TestCase):
    def setUp(self):
        self.labels = benchmark.load_manifest()
        self.images = benchmark.expected_images(self.labels)
        self.run = {
            "run_schema_version": benchmark.RUN_VERSION,
            "benchmark": benchmark.identity(),
            "metadata": {
                "engine": "test", "engine_version": "1", "preprocessing": "none",
                "environment": {"system": "test"}, "setup_seconds": 2,
            },
            "items": {
                row["id"]: {"text": row["reference_latex"],
                            "image_sha256": self.images[row["id"]], "seconds": 0.25}
                for row in self.labels["items"]
            },
        }

    def test_score_and_microaveraged_edits(self):
        score = benchmark.score_run(self.labels, self.images, self.run)
        self.assertEqual(score["summary"]["exact_matches"], 35)
        self.assertEqual(score["summary"]["token_edit_rate"], 0)
        self.assertEqual(score["summary"]["reference_tokens"], 605)
        self.assertEqual(score["summary"]["recognition_seconds"], 9)
        self.assertEqual(list(score["excluded_items"]), ["hw-16"])

        self.run["items"]["hw-16"]["text"] = "arbitrary"
        self.run["items"]["hw-36"]["text"] = "W=f"  # One deletion from four tokens.
        self.run["items"]["hw-31"]["text"] = ""  # An observed blank, distinct from a missing row.
        score = benchmark.score_run(self.labels, self.images, self.run)
        summary = score["summary"]
        self.assertEqual(summary["exact_matches"], 33)
        self.assertEqual(summary["exact_match_rate"], 33 / 35)
        self.assertEqual(summary["token_edits"], 5)
        self.assertEqual(summary["token_edit_rate"], 5 / summary["reference_tokens"])
        self.assertEqual(score["items"]["hw-36"]["token_edit_rate"], 0.25)
        self.assertEqual(score["items"]["hw-31"]["token_edit_rate"], 1)

    def test_reject_incomplete_or_mismatched_runs(self):
        incomplete = deepcopy(self.run)
        incomplete["items"]["unexpected"] = incomplete["items"].pop("hw-16")
        with self.assertRaisesRegex(ValueError, r"missing: \['hw-16'\]; extra: \['unexpected'\]"):
            benchmark.score_run(self.labels, self.images, incomplete)

        for field, bad in (("benchmark_version", 2), ("manifest_sha256", "other")):
            changed = deepcopy(self.run)
            changed["benchmark"][field] = bad
            with self.subTest(field=field), self.assertRaisesRegex(ValueError, "different benchmark"):
                benchmark.score_run(self.labels, self.images, changed)

        self.run["items"]["hw-16"]["image_sha256"] = self.images["hw-01"]
        with self.assertRaisesRegex(ValueError, "Run image hash mismatch for hw-16"):
            benchmark.score_run(self.labels, self.images, self.run)

    def test_reject_bad_timing_and_duplicate_json_keys(self):
        self.run["items"]["hw-01"]["seconds"] = float("nan")
        with self.assertRaisesRegex(ValueError, "nonnegative seconds"):
            benchmark.score_run(self.labels, self.images, self.run)
        with tempfile.TemporaryDirectory() as scratch:
            path = Path(scratch) / "run.json"
            path.write_text('{"items":{"hw-01": {}, "hw-01": {}}}', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "Duplicate JSON key 'hw-01'"):
                benchmark.read_json(path)


class HandwrittenNormalizationTest(unittest.TestCase):
    def test_supported_equivalences(self):
        for expected, observed in (
            (r"(A\cup B)", r"$\left(A\cup B\right)$"),
            (r"\frac{P(A\mid B)}{P(B)}", r"\[\displaystyle\dfrac{P(A|B)}{P(B)}\]"),
            (r"[\{x\}]", r"$$\left[\left\{x\right\}\right]$$"),
            (r"(P(A\mid B))", r"\left(P(A\middle\vert B)\right)"),
            (r"x+\frac{1}{2}", r"\textstyle x+\tfrac{1}{2}"),
            ("xyz", r"\scriptstyle x\,\!\:\;\quad\qquad\ y\scriptscriptstyle z"),
            (r"x_0^2+\sin^2\theta", "x₀² + \\sin^{2}θ"),
            (r"x_{12}^3", "x₁₂³"),
            (r"x^\alpha", "x^{α}"),
            (r"\sum_{i=1}^n", r"\(\sum\limits_{i=1}^{n}\)"),
            (r"\sum_{i=1}^n", r"\sum\nolimits_{i=1}^n"),
            (r"\alpha\times\beta-\pi", "α×β−π"),
            (r"\Delta\cdot\omega\div\theta", "Δ⋅ω÷θ"),
            (r"\sum_{i=1}^n A_i\cap B_i\cup C_i", "∑_{i=1}^n A_i∩B_i∪C_i"),
            (r"a\cdot b", "a·b"),
            ("f'(x)", "f′(x)"),
        ):
            with self.subTest(observed=observed):
                self.assertEqual(benchmark.formula_tokens(expected), benchmark.formula_tokens(observed))

    def test_meaningful_structures_are_distinct(self):
        for expected, observed in (
            (r"P(A\mid B)", "P(A/B)"),
            (r"A\cup B", r"A\cap B"),
            (r"a\cdot b", r"a\times b"),
            ("a+b", "a-b"),
            (r"\sum_{i=1}^n", r"\sum_{i=0}^n"),
            (r"\sum_{i=1}^n", r"\sum_{i=1}"),
            (r"\sum_{i=1}^n", r"\Sigma_{i=1}^n"),
            ("x_0", "x_O"),
            ("x^2", "x_2"),
            ("x^{23}", "x^23"),
            (r"\frac{a}{b}", "a/b"),
            (r"\frac{a}{b}", r"\frac{b}{a}"),
            (r"-\sin x", r"\sin x"),
            (r"\sin^{-1}x", r"\arcsin x"),
            (r"\left. x \right|_{0}", ".x|_0"),
            (r"\sin x", r"\sinx"),
            ("x,", "x"),
        ):
            with self.subTest(observed=observed):
                self.assertNotEqual(benchmark.formula_tokens(expected), benchmark.formula_tokens(observed))


if __name__ == "__main__":
    unittest.main()
