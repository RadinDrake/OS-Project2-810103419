#!/usr/bin/env python3
"""End-to-end tests for os_project2.

Every run happens in a fresh temporary directory (the program writes
output.txt into its working directory) and under a timeout, so a hang is
reported as a failure instead of blocking the suite.
"""

import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

import reference  # noqa: E402

BINARY = os.path.join(ROOT, "os_project2")
TIMEOUT = 120
TOLERANCE = 1e-6
DEFAULT_WINDOW = 44100

ROW_RE = re.compile(r"ROW (\d+) (\d+)\Z")
CHUNK_RE = re.compile(r"CHUNK (\d+)((?: -?\d+\.\d{6})*)\Z")


class Run:
    def __init__(self, workdir, proc):
        self.dir = workdir
        self.rc = proc.returncode
        self.stdout = proc.stdout
        self.stderr = proc.stderr
        self.output_path = os.path.join(workdir, "output.txt")

    @property
    def output(self):
        if not os.path.exists(self.output_path):
            return None
        with open(self.output_path) as f:
            return f.read()

    def leftovers(self):
        return sorted(n for n in os.listdir(self.dir) if n.startswith("output.txt.tmp"))


def fmt(value):
    return repr(float(value))


def rows_to_text(rows, sep=" "):
    return "".join(sep.join(fmt(v) for v in row) + "\n" for row in rows)


def run_program(input_bytes, args=(), env=None, workdir=None, input_name="input.txt",
                preexisting_output=None):
    own_dir = workdir is None
    workdir = workdir or tempfile.mkdtemp(prefix="os2-test-")
    path = os.path.join(workdir, input_name)
    if input_bytes is not None:
        with open(path, "wb") as f:
            f.write(input_bytes)
    if preexisting_output is not None:
        with open(os.path.join(workdir, "output.txt"), "w") as f:
            f.write(preexisting_output)
    full_env = dict(os.environ)
    if env:
        full_env.update(env)
    try:
        proc = subprocess.run([BINARY, input_name] + [str(a) for a in args],
                              cwd=workdir, capture_output=True, text=True,
                              timeout=TIMEOUT, env=full_env)
    except subprocess.TimeoutExpired:
        raise AssertionError("program timed out (hang?)")
    run = Run(workdir, proc)
    run.owns_dir = own_dir
    return run


def cleanup(run):
    shutil.rmtree(run.dir, ignore_errors=True)


def parse_output(text):
    """Strictly parses output.txt into [[chunk, ...], ...]; asserts the format."""
    assert text.endswith("\n") or text == "", "output must end with a newline"
    lines = text.split("\n")[:-1] if text else []
    rows = []
    expected_chunks = 0
    for line in lines:
        m = ROW_RE.match(line)
        if m:
            assert expected_chunks == 0, "ROW before all CHUNKs of previous row"
            assert int(m.group(1)) == len(rows), "ROW sequence out of order"
            rows.append([])
            expected_chunks = int(m.group(2))
            continue
        m = CHUNK_RE.match(line)
        assert m, "malformed line: %r" % line[:80]
        assert rows, "CHUNK before any ROW"
        assert expected_chunks > 0, "too many CHUNK records in row"
        assert int(m.group(1)) == len(rows[-1]), "CHUNK id out of order"
        rows[-1].append([float(v) for v in m.group(2).split()])
        expected_chunks -= 1
    assert expected_chunks == 0, "missing CHUNK records at end of output"
    return rows


def check_against_reference(run, rows, window=DEFAULT_WINDOW, where=""):
    assert run.rc == 0, "exit code %d, stderr: %s %s" % (run.rc, run.stderr[-300:], where)
    assert run.stdout == "", "stdout must stay empty"
    assert run.leftovers() == [], "temporary files left behind"
    text = run.output
    assert text is not None, "output.txt missing"
    got = parse_output(text)
    want = reference.process(rows, window)
    assert len(got) == len(want), "row count %d != %d" % (len(got), len(want))
    for r, (g_chunks, w_chunks) in enumerate(zip(got, want)):
        assert len(g_chunks) == len(w_chunks), "row %d: chunk count %d != %d" % (
            r, len(g_chunks), len(w_chunks))
        for c, (g, w) in enumerate(zip(g_chunks, w_chunks)):
            assert len(g) == window, "row %d chunk %d: wrong length" % (r, c)
            for i, (a, b) in enumerate(zip(g, w)):
                assert abs(a - b) <= TOLERANCE, "row %d chunk %d value %d: %r vs %r %s" % (
                    r, c, i, a, b, where)


def expect_failure(input_bytes, args=(), preexisting="OLD CONTENT\n", line=None, **kw):
    run = run_program(input_bytes, args, preexisting_output=preexisting, **kw)
    try:
        assert run.rc != 0, "expected a non-zero exit code"
        assert run.stdout == "", "stdout must stay empty"
        assert run.stderr.strip() != "", "an error message on stderr is required"
        assert run.leftovers() == [], "temporary output left behind"
        if preexisting is not None:
            assert run.output == preexisting, "previous output.txt was modified"
        if line is not None:
            assert ("line %d" % line) in run.stderr, "error must name physical line %d: %s" % (
                line, run.stderr)
    finally:
        cleanup(run)


def ok(input_bytes, rows, args=(), window=DEFAULT_WINDOW, env=None):
    run = run_program(input_bytes, args, env=env)
    try:
        check_against_reference(run, rows, window)
    finally:
        cleanup(run)
    return run


def rng_values(rnd, n, scale=1.0, heavy_tail=False):
    vals = [rnd.uniform(-scale, scale) for _ in range(n)]
    if heavy_tail and n >= 50:
        for i in rnd.sample(range(n), max(1, n // 20)):
            vals[i] *= rnd.choice([10.0, -10.0, 50.0])
    return vals


# --------------------------------------------------------------------- tests

def test_statement_example():
    run = run_program(b"1 2 3\n5 5 5 5 5 5 5 5\n", args=(4, 2))
    try:
        expected = ("ROW 0 0\nROW 1 2\n"
                    "CHUNK 0 0.000000 0.000000 0.000000 0.000000\n"
                    "CHUNK 1 0.000000 0.000000 0.000000 0.000000\n")
        assert run.rc == 0 and run.output == expected, (run.rc, run.output, run.stderr)
    finally:
        cleanup(run)


def test_valid_input_forms():
    rnd = random.Random(1)
    rows = [[rnd.uniform(-5, 5) for _ in range(9)] for _ in range(3)]
    ok(rows_to_text(rows, sep="\t").encode(), rows, args=(3,), window=3)
    ok(rows_to_text(rows, sep="   ").encode(), rows, args=(3,), window=3)
    ok(("  " + "\t ".join(fmt(v) for v in rows[0]) + " \t\n").encode(), rows[:1],
       args=(3,), window=3)
    ok(rows_to_text(rows).encode().rstrip(b"\n"), rows, args=(3,), window=3)  # no final newline
    # exact token grammar: sign, dot forms, exponent forms
    text = b"+1 -2 .5 5. 1e2 1E-2 -.5e+1 007 0 -0 0.0e0\n"
    values = [1, -2, 0.5, 5, 100, 0.01, -5, 7, 0, 0, 0]
    ok(text, [values], args=(3,), window=3)
    ok(b"1e100 -1e100 0 1 2 3\n", [[1e100, -1e100, 0, 1, 2, 3]], args=(3,), window=3)


def test_blank_lines_and_sequence():
    text = b"\n   \n1 2 3 4\n\t\n\n5 6 7 8\n \n"
    ok(text, [[1, 2, 3, 4], [5, 6, 7, 8]], args=(2,), window=2)
    run = run_program(b"", args=(2,))
    try:
        assert run.rc == 0 and run.output == "", "empty file -> empty successful output"
    finally:
        cleanup(run)
    run = run_program(b"\n  \n\t\n", args=(2,))
    try:
        assert run.rc == 0 and run.output == "", "blank-only file -> empty output"
    finally:
        cleanup(run)


def test_crlf_line_endings():
    ok(b"1 2 3 4\r\n5 6 7 8\r\n", [[1, 2, 3, 4], [5, 6, 7, 8]], args=(2,), window=2)


def test_invalid_tokens():
    bad = ["12abc", "0x10", "NaN", "nan", "Infinity", "-Infinity", "inf", "1e", "1e+",
           "+", "-", ".", "e5", "1..2", "1,5", "--1", "1e101", "-1e101", "1e400",
           "1e-400", "1_0", "١٢٣", "1e5.5", "0x", "1f", "1d3"]
    for token in bad:
        data = ("1 2 3\n%s 4\n" % token).encode()
        expect_failure(data, args=(2,), line=2)
    expect_failure(b"1 2\x00 3\n", args=(2,), line=1)


def test_error_line_numbers_count_blank_lines():
    expect_failure(b"\n\n1 2\n\n  \n3 x 4\n", args=(2,), line=6)
    expect_failure(b"1 2\n3 4\nbad", args=(2,), line=3)


def test_too_many_samples():
    rows_ok = [[float(i % 1000) for i in range(100000)]]
    ok(rows_to_text(rows_ok).encode(), rows_ok, args=(25000,), window=25000)
    over = rows_to_text([[0.0] * 100001]).encode()
    expect_failure(over, args=(25000,), line=1)
    expect_failure(b"1 2 3\n" + over, args=(2,), line=2)


def test_bad_file_arguments():
    run = run_program(None, preexisting_output="OLD\n", input_name="missing.txt")
    try:
        assert run.rc != 0 and run.stderr and run.output == "OLD\n", run.stderr
    finally:
        cleanup(run)
    workdir = tempfile.mkdtemp(prefix="os2-test-")
    try:
        os.mkdir(os.path.join(workdir, "adir"))
        run = run_program(None, workdir=workdir, input_name="adir")
        assert run.rc != 0 and run.stderr and run.output is None, "directory as input"
        run = run_program(None, workdir=workdir, input_name="")
        assert run.rc != 0 and run.stderr and run.output is None, "empty path"
        if os.geteuid() != 0:
            unreadable = os.path.join(workdir, "secret.txt")
            with open(unreadable, "w") as f:
                f.write("1 2 3\n")
            os.chmod(unreadable, 0)
            run = run_program(None, workdir=workdir, input_name="secret.txt")
            assert run.rc != 0 and run.stderr and run.output is None, "unreadable file"
    finally:
        shutil.rmtree(workdir, ignore_errors=True)


def test_bad_command_line():
    cases = [(1,), (0,), (44101,), (-4,), ("4x",), (" 4",), ("+4",), ("4.0",), ("",),
             (4, 0), (4, 5), (4, -1), (4, "x"), (4, 2, 1), (99999999999999999999,)]
    for args in cases:
        expect_failure(b"1 2 3 4\n", args=args, preexisting=None)
    run = subprocess.run([BINARY], capture_output=True, text=True, timeout=20)
    assert run.returncode != 0 and run.stderr, "missing input path argument"


def test_outlier_thresholds():
    rnd = random.Random(2)
    for n in (1, 2, 49, 50, 51, 52, 99, 100, 101, 149, 150, 151, 500, 1001):
        row = rng_values(rnd, n, heavy_tail=True)
        ok(rows_to_text([row]).encode(), [row], args=(2,), window=2)
        perm = list(range(n))
        rnd.shuffle(perm)
        row = [float(v) for v in perm]  # distinct values 0..n-1
        ok(rows_to_text([row]).encode(), [row], args=(2,), window=2)


def test_percentile_boundaries_with_duplicates():
    for n in (50, 100, 200):
        row = [1.0] * n
        row[0], row[-1] = -100.0, 100.0
        ok(rows_to_text([row]).encode(), [row], args=(2,), window=2)
    row = [0.0] * 60 + [1.0] * 40
    ok(rows_to_text([row]).encode(), [row], args=(2,), window=2)


def test_normalization():
    ok(b"3 3 3 3\n3 3 3\n", [[3, 3, 3, 3], [3, 3, 3]], args=(2,), window=2)
    ok(b"-4 -3 -2 -1\n-1 -2 -3 -4\n", [[-4, -3, -2, -1], [-1, -2, -3, -4]], args=(2,), window=2)
    ok(b"1 2 3 4\n10 20 30 40\n", [[1, 2, 3, 4], [10, 20, 30, 40]], args=(2,), window=2)
    big = [-1e100, 1e100, 0.0, 5e99, -5e99, 1.0]
    ok(rows_to_text([big]).encode(), [big], args=(3,), window=3)
    tiny = [1e-300, 2e-300, 3e-300, 5e-300]
    ok(rows_to_text([tiny]).encode(), [tiny], args=(2,), window=2)
    # outliers take part in min and max
    row = [0.0] * 98 + [1000.0, -1000.0]
    ok(rows_to_text([row]).encode(), [row], args=(2,), window=2)
    # rows are normalized independently
    rows = [[0, 1, 2, 3], [100, 200, 300, 400], [-7, 7, 0, 1]]
    ok(rows_to_text(rows).encode(), rows, args=(2,), window=2)


def test_window_boundaries_small():
    rnd = random.Random(3)
    w = 7
    for n in (1, w - 1, w, w + 1, 2 * w - 1, 2 * w, 2 * w + 1, 3 * w):
        row = rng_values(rnd, n)
        ok(rows_to_text([row]).encode(), [row], args=(w,), window=w)


def test_window_boundaries_default():
    rnd = random.Random(4)
    w = DEFAULT_WINDOW
    for n in (w - 1, w, w + 1, 2 * w):
        row = rng_values(rnd, n, heavy_tail=True)
        ok(rows_to_text([row]).encode(), [row], window=w)


def test_zero_windows_row_between_rows():
    rnd = random.Random(5)
    rows = [rng_values(rnd, 20), rng_values(rnd, 3), rng_values(rnd, 8), [4.5]]
    run = run_program(rows_to_text(rows).encode(), args=(8,), env={"OS2_TRACE": "1"})
    try:
        check_against_reference(run, rows, 8)
        text = run.output
        assert "ROW 1 0\nROW 2 1\n" in text, text[:200]
        spawned = [l for l in run.stderr.splitlines() if l.startswith("[trace] spawn")]
        assert len(spawned) == 2 + 0 + 1 + 0, "workers only for full windows"
    finally:
        cleanup(run)


def test_repair_rules():
    # Window [0,1] holds two adjacent outliers (0 and 99): no healthy sample -> 0.
    base = [float(v) for v in range(1, 99)]
    row = base[:10] + [0.0, 99.0] + base[10:]
    ok(rows_to_text([row]).encode(), [row], args=(2,), window=2)
    # Adjacent outliers inside a wider window, with neighbours only on one side.
    row = [float(v) for v in range(1, 99)]
    row = [0.0, 99.0] + row
    ok(rows_to_text([row]).encode(), [row], args=(4,), window=4)
    row = [float(v) for v in range(1, 99)] + [0.0, 99.0]
    ok(rows_to_text([row]).encode(), [row], args=(5,), window=5)
    # Outlier at a window edge must not borrow from the neighbouring window.
    row = [float(v) for v in range(1, 99)]
    row.insert(5, 0.0)
    row.insert(10, 99.0)
    ok(rows_to_text([row]).encode(), [row], args=(5,), window=5)


def test_repair_fuzz():
    rnd = random.Random(6)
    for case in range(40):
        n = rnd.randint(50, 400)
        w = rnd.choice([2, 3, 5, 8, 13, 50])
        row = rng_values(rnd, n, heavy_tail=True)
        for _ in range(rnd.randint(0, 6)):
            row[rnd.randrange(n)] = rnd.choice([-1000.0, 1000.0, 0.0])
        ok(rows_to_text([row]).encode(), [row], args=(w,), window=w)


def test_many_rows_order():
    rnd = random.Random(7)
    rows = [rng_values(rnd, rnd.randint(1, 120), heavy_tail=True) for _ in range(60)]
    ok(rows_to_text(rows).encode(), rows, args=(6, 3), window=6)


def parse_trace(stderr):
    events = []
    for line in stderr.splitlines():
        m = re.match(r"\[trace\] (spawn|reap) row=(\d+) window=(\d+) pid=(\d+) live=(\d+)", line)
        if m:
            events.append((m.group(1), int(m.group(2)), int(m.group(3)),
                           int(m.group(4)), int(m.group(5))))
    return events


def test_worker_limit_and_one_worker_per_window():
    rnd = random.Random(8)
    n, w = 1000, 25  # 40 windows per row
    rows = [rng_values(rnd, n, heavy_tail=True), rng_values(rnd, 130, heavy_tail=True)]
    for limit in (1, 2, 3, 4):
        run = run_program(rows_to_text(rows).encode(), args=(w, limit),
                          env={"OS2_TRACE": "1"})
        try:
            check_against_reference(run, rows, w)
            events = parse_trace(run.stderr)
            spawns = [e for e in events if e[0] == "spawn"]
            reaps = [e for e in events if e[0] == "reap"]
            expected = {(r, j) for r, row in enumerate(rows) for j in range(len(row) // w)}
            assert {(e[1], e[2]) for e in spawns} == expected, "one worker per full window"
            assert len(spawns) == len(expected), "no window may get two workers"
            assert len(reaps) == len(spawns), "every worker must be reaped"
            assert max(e[4] for e in events) <= limit, "more than C live workers"
            if limit > 1:
                assert max(e[4] for e in events) == limit, "workers should run in groups of C"
            assert len({e[3] for e in spawns}) == len(spawns), "distinct processes"
        finally:
            cleanup(run)


def test_default_worker_limit_is_four():
    rnd = random.Random(9)
    row = rng_values(rnd, 400)
    run = run_program(rows_to_text([row]).encode(), args=(10,), env={"OS2_TRACE": "1"})
    try:
        check_against_reference(run, [row], 10)
        assert max(e[4] for e in parse_trace(run.stderr)) == 4
    finally:
        cleanup(run)


def test_large_row_default_window():
    rnd = random.Random(10)
    rows = [rng_values(rnd, 100000, heavy_tail=True), rng_values(rnd, 100000)]
    ok(rows_to_text(rows).encode(), rows, window=DEFAULT_WINDOW)


def test_large_row_many_small_windows():
    rnd = random.Random(11)
    rows = [rng_values(rnd, 100000, heavy_tail=True)]
    ok(rows_to_text(rows).encode(), rows, args=(1000, 4), window=1000)
    ok(rows_to_text(rows).encode(), rows, args=(20000, 1), window=20000)
    ok(rows_to_text(rows).encode(), rows, args=(44100, 2), window=44100)


def test_failure_after_good_rows_leaves_no_output():
    rnd = random.Random(12)
    good = rows_to_text([rng_values(rnd, 30), rng_values(rnd, 30)]).encode()
    expect_failure(good + b"1 2 oops 4\n", args=(5,), line=3)
    expect_failure(good + b"1 2 oops 4\n", args=(5,), preexisting=None, line=3)


def test_existing_output_replaced_on_success():
    run = run_program(b"1 2 3 4\n", args=(2,), preexisting_output="STALE DATA\n")
    try:
        assert run.rc == 0
        assert "STALE" not in run.output and run.output.startswith("ROW 0 2\n")
    finally:
        cleanup(run)


def test_no_zombies_after_run():
    rnd = random.Random(13)
    rows = [rng_values(rnd, 400)]
    run = run_program(rows_to_text(rows).encode(), args=(10, 4), env={"OS2_TRACE": "1"})
    try:
        check_against_reference(run, rows, 10)
        events = parse_trace(run.stderr)
        assert events and events[-1][4] == 0, "live worker counter must return to 0"
    finally:
        cleanup(run)


def find_sample_input():
    for base in (ROOT, os.path.dirname(ROOT), os.path.dirname(os.path.dirname(ROOT))):
        candidate = os.path.join(base, "input.txt")
        if os.path.isfile(candidate):
            return candidate
    return None


def test_provided_input_txt():
    path = find_sample_input()
    if path is None:
        print("    (input.txt not found, skipped)")
        return
    with open(path, "rb") as f:
        data = f.read()
    rows = []
    for line in data.decode().split("\n"):
        if line.strip(" \t\r"):
            rows.append([float(t) for t in line.split()])
    for args, window in (((), DEFAULT_WINDOW), ((10000, 2), 10000), ((1000, 4), 1000)):
        ok(data, rows, args=args, window=window)


TESTS = [obj for name, obj in sorted(globals().items()) if name.startswith("test_")]
ORDER = [
    test_statement_example,
    test_valid_input_forms,
    test_blank_lines_and_sequence,
    test_crlf_line_endings,
    test_invalid_tokens,
    test_error_line_numbers_count_blank_lines,
    test_too_many_samples,
    test_bad_file_arguments,
    test_bad_command_line,
    test_outlier_thresholds,
    test_percentile_boundaries_with_duplicates,
    test_normalization,
    test_window_boundaries_small,
    test_window_boundaries_default,
    test_zero_windows_row_between_rows,
    test_repair_rules,
    test_repair_fuzz,
    test_many_rows_order,
    test_worker_limit_and_one_worker_per_window,
    test_default_worker_limit_is_four,
    test_large_row_default_window,
    test_large_row_many_small_windows,
    test_failure_after_good_rows_leaves_no_output,
    test_existing_output_replaced_on_success,
    test_no_zombies_after_run,
    test_provided_input_txt,
]
assert set(ORDER) == set(TESTS), "every test_* function must be listed in ORDER"


def main():
    if not os.path.exists(BINARY):
        print("missing %s; run `make` first" % BINARY, file=sys.stderr)
        return 2
    failed = []
    for test in ORDER:
        try:
            test()
            print("PASS  %s" % test.__name__)
        except Exception as exc:  # noqa: BLE001 - report every failing test
            failed.append(test.__name__)
            print("FAIL  %s: %s" % (test.__name__, exc))
            if os.environ.get("TEST_VERBOSE"):
                traceback.print_exc()
    print("\n%d/%d tests passed" % (len(ORDER) - len(failed), len(ORDER)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
