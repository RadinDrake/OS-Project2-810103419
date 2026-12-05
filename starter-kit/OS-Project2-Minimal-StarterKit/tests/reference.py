"""Independent reference implementation of the processing contract.

It shares no code with the C++ program: it is written directly from the
project statement, uses Python floats and bisect, and works on a list of
rows (each row a list of floats). It returns, for every row, the list of
chunks (one list of W corrected values per full window).
"""

import re
from bisect import bisect_left, bisect_right

TOKEN_RE = re.compile(r"[+-]?([0-9]+(\.[0-9]*)?|\.[0-9]+)([eE][+-]?[0-9]+)?\Z")
MAX_ABS = 1e100
MAX_SAMPLES = 100000


def valid_token(text):
    """True when `text` is an acceptable numeric token of the statement."""
    if not TOKEN_RE.match(text):
        return False
    try:
        value = float(text)
    except OverflowError:
        return False
    if value != value or abs(value) > MAX_ABS:
        return False
    if value != 0.0 and abs(value) < 2.2250738585072014e-308:
        return False  # subnormal results count as underflow
    return True


def outlier_mask(x):
    n = len(x)
    if n < 50:
        return [0] * n
    s = sorted(x)
    low = s[(n - 1) // 50]
    high = s[(49 * (n - 1) + 49) // 50]
    return [1 if (v < low or v > high) else 0 for v in x]


def minmax(x):
    a, b = min(x), max(x)
    if a == b:
        return [0.0] * len(x)
    out = []
    for v in x:
        y = (v - a) / (b - a)
        if y < 0.0 and y > -1e-12:
            y = 0.0
        if y > 1.0 and y < 1.0 + 1e-12:
            y = 1.0
        out.append(y)
    return out


def repair(window_values, window_mask):
    """Replace flagged samples by the mean of the nearest healthy neighbours."""
    healthy = [i for i, m in enumerate(window_mask) if not m]
    out = []
    for i, v in enumerate(window_values):
        if not window_mask[i]:
            out.append(v)
            continue
        k = bisect_left(healthy, i)
        left = window_values[healthy[k - 1]] if k > 0 else None
        r = bisect_right(healthy, i)
        right = window_values[healthy[r]] if r < len(healthy) else None
        if left is not None and right is not None:
            out.append((left + right) / 2.0)
        elif left is not None:
            out.append(left)
        elif right is not None:
            out.append(right)
        else:
            out.append(0.0)
    return out


def process(rows, window):
    result = []
    for x in rows:
        mask = outlier_mask(x)
        y = minmax(x)
        k = len(x) // window
        chunks = []
        for j in range(k):
            lo, hi = j * window, (j + 1) * window
            chunks.append(repair(y[lo:hi], mask[lo:hi]))
        result.append(chunks)
    return result


def format_output(result, window):
    lines = []
    for seq, chunks in enumerate(result):
        lines.append("ROW %d %d" % (seq, len(chunks)))
        for cid, chunk in enumerate(chunks):
            lines.append("CHUNK %d %s" % (cid, " ".join("%.6f" % v for v in chunk)))
    return "".join(line + "\n" for line in lines)
