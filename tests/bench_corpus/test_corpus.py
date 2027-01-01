"""Fast harness checks. No compiler or benchmark execution is needed."""

from contextlib import redirect_stderr, redirect_stdout
from io import StringIO
from pathlib import Path
import signal
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import Mock, patch

import corpus
import telemetry


class HarnessTests(unittest.TestCase):
    def test_sources(self):
        files, errors = corpus.inventory(corpus.HERE)
        self.assertFalse(errors)
        self.assertEqual(set(files), set(range(1, 26)))
        for paths in files.values():
            self.assertEqual(len(paths), 1)
            source = paths[0].read_text()
            self.assertIn(len(source.splitlines()), range(120, 351))
            self.assertEqual(source.count("clock_gettime("), 2)

    def test_output_is_a_single_bounded_record(self):
        largest = b"CHK=18446744073709551615 NS=9223372036854775807\n"
        self.assertEqual(corpus.parse_output(largest), (str(2**64 - 1), 2**63 - 1))
        self.assertEqual(corpus.parse_output(b"CHK=0 NS=1"), ("0", 1))
        for text in (b"", b"CHK=-1 NS=1", b"CHK=1 NS=0", b"CHK=1 NS=-5", b"CHK=01 NS=2",
                     b"prefix CHK=0 NS=1", largest * 2, largest + b"extra",
                     b"CHK=18446744073709551616 NS=1", b"CHK=0 NS=9223372036854775808"):
            with self.subTest(text=text), self.assertRaises(corpus.Failure):
                corpus.parse_output(text)

    def test_nonzero_exit_overrules_valid_output(self):
        for code in (1, -signal.SIGSEGV, -signal.SIGALRM):
            result = subprocess.CompletedProcess([], code, b"CHK=1 NS=20\n", b"")
            with patch("subprocess.run", return_value=result), self.assertRaises(corpus.Failure):
                corpus.execute("binary", "1")
        with patch("subprocess.run", side_effect=subprocess.TimeoutExpired("test", 17)):
            with self.assertRaisesRegex(corpus.Failure, "timeout"):
                corpus.execute("binary", None)

    def run_fixture(self, bad=None, optimized=110, profile_error=False):
        tools = Mock()
        tools.build.side_effect = lambda source, mode, row: mode
        if profile_error:
            tools.inspect.side_effect = corpus.Failure("sample failed")
        seen = {mode: 0 for mode in corpus.MODES}

        def run(args, timeout, data=None):
            mode = args[-1]
            index = seen[mode]
            seen[mode] += 1
            check = 3 if (mode, index) == bad else 2
            base = optimized if mode == "-O" else 100
            ns = (999, base - 1, base + 1)[index]
            line = f"CHK={check} NS={ns}\n".encode()
            return subprocess.CompletedProcess(args, 0, line, b"")

        with patch("corpus.launch", side_effect=run):
            row = corpus.benchmark(Path("fixture.swift"), 2, tools)
        return row, tools

    def test_warmup_and_every_mode_are_checked(self):
        for mode in corpus.MODES:
            for sample in range(3):
                with self.subTest(mode=mode, sample=sample):
                    row, _ = self.run_fixture(bad=(mode, sample))
                    self.assertTrue(row["errors"])
                    self.assertIn("expected", row["errors"][0])

    def test_even_median_exact_threshold_and_profile_failure(self):
        row, tools = self.run_fixture()
        self.assertFalse(row["errors"])
        self.assertEqual(row["ratio"], 1.1)
        self.assertEqual(row["ns"]["swiftc"], [99, 101])
        tools.inspect.assert_not_called()
        row, tools = self.run_fixture(optimized=111, profile_error=True)
        tools.inspect.assert_called_once_with("-O", "2")
        self.assertEqual(row["errors"], ["profile sample failed"])

    def test_build_refusal_does_not_skip_other_modes(self):
        tools = Mock()

        def build(source, mode, row):
            if mode == "-Onone":
                raise corpus.Failure("refused")
            return mode

        tools.build.side_effect = build
        with patch("corpus.execute", return_value=("5", 100, b"")):
            row = corpus.benchmark(Path("fixture.swift"), 1, tools)
        self.assertEqual(row["errors"], ["-Onone build refused"])
        self.assertEqual(set(row["median_ns"]), {"swiftc", "-O", "-Osize"})

    def test_sampling_rechecks_checksum(self):
        tools = object.__new__(corpus.Toolchain)
        with TemporaryDirectory() as work:
            tools.work = Path(work)
            tools.sampler = tools.work / "sample.o"
            tools.sampler.touch()
            tools.link = Mock()
            wrong = subprocess.CompletedProcess([], 0, b"CHK=42 NS=10\n", b"")
            with patch("corpus.profile", side_effect=lambda b, p, c, run: run(p)), \
                    patch("corpus.launch", return_value=wrong):
                with self.assertRaisesRegex(corpus.Failure, "expected 1"):
                    tools.inspect("optimized", "1")

    def test_reference_comparison_ranks_only_verified_profiles(self):
        rows = [
            {"name": "01_a", "errors": [], "ratio": 1.2, "profile": {}, "chk": "1"},
            {"name": "02_b", "errors": [], "ratio": 3.0, "profile": {}, "chk": "2"},
            {"name": "03_c", "errors": ["failed"], "ratio": 4.0, "profile": {}, "chk": "3"},
            {"name": "04_d", "errors": [], "ratio": 1.1, "chk": "4"},
        ]
        tools = Mock()
        tools.inspect_reference.return_value = {"samples": 72}
        with redirect_stderr(StringIO()):
            corpus.compare_references(rows, tools, 1, None)
        tools.inspect_reference.assert_called_once_with(corpus.HERE / "corpus_02_b.swift", "2")
        self.assertEqual(rows[1]["reference_profile"], {"samples": 72})

    def test_reference_replay_failure_lowers_coverage(self):
        tools = object.__new__(corpus.Toolchain)
        tools.swiftc, tools.target, tools.work = "swiftc", [], Path("work")
        tools.link, tools.inspect = Mock(), Mock()
        counts = telemetry.Counts(instructions=1).report({})
        profile = {"function": "fixture", "samples": 10, "in_program": 10, "hits": 8,
                   "external": 0, "libraries": [], "hot": counts, "all": counts}
        failed = {"name": "01_a", "errors": [], "ratio": 2.0, "profile": profile, "chk": "1"}
        wrong = subprocess.CompletedProcess([], 0, b"CHK=9 NS=10\n", b"")
        with patch("corpus.command"), patch("corpus.launch", return_value=wrong), redirect_stderr(StringIO()):
            corpus.compare_references([failed], tools, 1, None)
        self.assertEqual(failed["errors"], ["reference profile CHK=9, expected 1"])
        tools.inspect.assert_not_called()
        others = [{"name": f"{n:02}_b", "errors": [], "ratio": 1.0, "chk": "1"} for n in range(2, 26)]
        with redirect_stdout(StringIO()) as out:
            self.assertEqual(corpus.report([failed] + others, [], 1), 24)
        self.assertIn("coverage=24/25", out.getvalue())
        self.assertIn("| 01_a | FAIL |", out.getvalue())
        self.assertIn("| 01_a | `fixture` | 8/10/10 |", out.getvalue())

    def test_load_limit_is_strict(self):
        with patch("corpus.os.getloadavg", side_effect=[(9.0,), (8.5,)]), \
                patch("corpus.time.sleep") as pause, redirect_stderr(StringIO()):
            corpus.wait_for_capacity(9.0)
        pause.assert_called_once()

    def test_duplicate_and_missing_numbers_fail_closed(self):
        with TemporaryDirectory() as directory:
            root = Path(directory)
            for n in range(1, 25):
                (root / f"corpus_{n:02}_a.swift").touch()
            (root / "corpus_09_duplicate.swift").touch()
            (root / "corpus_26_extra.swift").touch()
            row, _ = self.run_fixture()
            with patch("corpus.HERE", root), patch("corpus.Toolchain"), \
                    patch("corpus.benchmark", return_value=row), \
                    patch("sys.argv", ["runner", directory]), redirect_stderr(StringIO()), \
                    redirect_stdout(StringIO()) as out:
                self.assertNotEqual(corpus.main(), 0)
            self.assertIn("coverage=23/25", out.getvalue())
            self.assertIn("unexpected source", out.getvalue())


class TelemetryTests(unittest.TestCase):
    listing = """\
_entry:
0000000100001000 stp x29, x30, [sp, #-16]!
0000000100001004 bl 0x100001018
0000000100001008 bl _hot
000000010000100c bl 0x100008000 ; symbol stub for: _swift_retain
0000000100001010 blr x8
0000000100001014 ret
_hot:
0000000100001018 str x9, [sp, #16]
000000010000101c ldur x0, [x29, #-8]
0000000100001020 ldr w3, [x8]
0000000100001024 bl 0x100008010 ; _swift_release
0000000100001028 bl _swift_bridgeObjectRetain
000000010000102c ret
"""

    def test_calls_and_sampling_use_separate_layouts(self):
        funcs, total = telemetry.disassemble(self.listing)
        self.assertEqual(total.calls["_hot"], 2)
        self.assertEqual(total.indirect, 1)
        self.assertEqual((total.loads, total.stores), (1, 1))
        report = total.report({s: s for s in total.calls})
        self.assertEqual([report[k] for k in ("retain", "release", "bridge")], [1, 1, 1])
        symbols = telemetry.symbol_map("8000 T _entry\n8018 t _hot\n8030 t _record", funcs)
        hits, seen = telemetry.attribute(b"pc 801c\npc 8020\npc 8030\npc fef00000\n", symbols, funcs)
        self.assertEqual(hits, {"_hot": 2})
        self.assertEqual(seen, 4)

    def test_anonymous_metadata_calls_and_shifted_addresses(self):
        listing = """\
_query:
0000000100001000 bl 0x100001008
0000000100001004 ret
0000000100001008 adrp x0, 1 ; 0x100002000
000000010000100c add x0, x0, #0
0000000100001010 adrp x1, 2 ; 0x100003000
0000000100001014 add x1, x1, #0x70
0000000100001018 mov x2, #0x9
000000010000101c b ___rapidc_instantiate_concrete_type
"""
        nm = "0000000100003070 s _symbolic Say_____G 4Main3JobV"
        functions, total = telemetry.disassemble(listing, nm)
        accessor = "_$sSay4Main3JobVGMa"
        self.assertEqual(total.calls, {accessor: 1})
        self.assertEqual(functions["_query"].instructions, 2)
        symbols = telemetry.symbol_map("9000 t _query", functions)
        hits, _ = telemetry.attribute(b"pc 9008\n", symbols, functions)
        self.assertEqual(hits, {accessor: 1})

    def test_hottest_function_is_sampled_instead_of_guessed(self):
        listing = self.listing.replace("_entry:", "_entry:\n0000000100000ffc nop")
        nm = b"8000 T _entry\n801c t _hot\n"
        replies = [listing.encode(), nm, nm]
        execute = Mock(return_value=b"pc 801c\n" * 81 + b"pc 8000\n" + b"external _free\n" * 3)
        data = telemetry.profile("normal", "sampled", Mock(side_effect=replies), execute)
        self.assertEqual(data["function"], "hot")
        self.assertEqual(data["hot"]["blr"], 0)
        self.assertEqual(data["all"]["blr"], 1)
        self.assertEqual(data["hits"], 81)
        self.assertEqual(data["libraries"], [["free", 3]])
        self.assertEqual(data["samples"], 85)
        execute.assert_called_once_with("sampled")

    def test_no_fake_hotspot_on_empty_disassembly(self):
        with self.assertRaises(ValueError):
            telemetry.disassemble("no instructions")


if __name__ == "__main__":
    unittest.main()
