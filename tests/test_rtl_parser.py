"""Check rtl/itch_parser.sv against the Python golden model.

Runs tb/tb_itch_parser.sv in Icarus Verilog on generated streams.
Skipped if iverilog is not installed.
"""

import os
import random
import shutil
import subprocess

import pytest

from gen import generate, write
from golden import export

ROOT = os.path.join(os.path.dirname(__file__), "..")
RTL = os.path.join(ROOT, "rtl", "itch_parser.sv")
TB = os.path.join(ROOT, "tb", "tb_itch_parser.sv")

IVERILOG = shutil.which("iverilog")
VVP = shutil.which("vvp")
pytestmark = pytest.mark.skipif(IVERILOG is None or VVP is None, reason="no iverilog")


@pytest.fixture(scope="module")
def sim(tmp_path_factory):
    out = tmp_path_factory.mktemp("sim") / "tb_parser"
    subprocess.run([IVERILOG, "-g2012", "-o", str(out), TB, RTL], check=True)
    return str(out)


def run(sim, vec_dir, *plusargs):
    p = subprocess.run([VVP, "-n", sim, f"+VEC={vec_dir}", *plusargs],
                       capture_output=True, text=True, check=True)
    return p.stdout


def make_vectors(tmp_path, count, seed, extra_frames=()):
    """Write a synthetic stream (optionally with extra raw frames spliced in)
    and export golden vectors for it."""
    src = tmp_path / "s.bin"
    write(generate(count, seed=seed), str(src))
    if extra_frames:
        data = bytearray(src.read_bytes())
        frames, i = [], 0
        while i < len(data):
            n = int.from_bytes(data[i:i + 2], "big")
            frames.append(bytes(data[i:i + 2 + n]))
            i += 2 + n
        rng = random.Random(seed)
        for raw in extra_frames:
            frames.insert(rng.randrange(2, len(frames)), len(raw).to_bytes(2, "big") + raw)
        src.write_bytes(b"".join(frames))
    vec = tmp_path / "vec"
    export(str(src), str(vec), locate=1)
    return vec


@pytest.mark.parametrize("gaps", [0, 30])
def test_matches_golden(sim, tmp_path, gaps):
    vec = make_vectors(tmp_path, 3000, seed=11)
    out = run(sim, vec, f"+GAPS={gaps}", "+SEED=3")
    assert "PASS" in out, out
    assert "min=2 max=2" in out, out


def test_skips_long_and_unknown_types(sim, tmp_path):
    # 'I' (NOII, 50 bytes) is longer than the parser's buffer; 'z' is not a
    # real ITCH type. Both must be skipped without losing sync.
    noii = b"I" + bytes(range(1, 50))
    unknown = b"z" + bytes(59)
    vec = make_vectors(tmp_path, 1500, seed=5, extra_frames=[noii, unknown] * 20)
    out = run(sim, vec)
    assert "PASS" in out, out


def test_checker_catches_errors(sim, tmp_path):
    # Corrupt one expected line; the testbench must report FAIL.
    vec = make_vectors(tmp_path, 500, seed=2)
    p = vec / "parser.hex"
    lines = p.read_text().splitlines()
    f = lines[100].split()
    f[5] = f"{int(f[5], 16) ^ 1:08x}"
    lines[100] = " ".join(f)
    p.write_text("\n".join(lines) + "\n")
    out = run(sim, vec)
    assert "FAIL" in out and "mismatched=1" in out, out
