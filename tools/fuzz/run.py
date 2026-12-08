#!/usr/bin/env python3
"""Differential fuzzer driver (Bytecode VM vs ARM64 JIT at threshold 0 and 2)."""

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Dict, Optional, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT_DIR = SCRIPT_DIR.parent.parent
sys.path.insert(0, str(SCRIPT_DIR))

from gen import Gen
from reduce import reduce_source


def run_one(binary: str, extra_args, code: str, env_overrides: Dict[str, str], timeout: float) -> Tuple[int, str, str]:
    env = os.environ.copy()
    env.update(env_overrides)
    with tempfile.NamedTemporaryFile("w", suffix=".scm", delete=False) as tf:
        tf.write(code)
        tmp_path = tf.name
    try:
        proc = subprocess.run(
            [binary, *extra_args, "-q", "-s", tmp_path],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            timeout=timeout,
            env=env,
        )
        return proc.returncode, proc.stdout, proc.stderr
    except subprocess.TimeoutExpired:
        return -999, "", "TIMEOUT"
    finally:
        try:
            os.unlink(tmp_path)
        except OSError:
            pass


def check_program(binary: str, code: str, timeout: float, base_env: Dict[str, str],
                  gnu_oracle: Optional[str] = None) -> Tuple[bool, Dict[str, Tuple[int, str, str]]]:
    runs = {
        "vm":  run_one(binary, ["--engine=vm"],  code, base_env, timeout),
        "jit0": run_one(binary, ["--engine=jit"], code, {**base_env, "GUILE_JIT_THRESHOLD": "0"}, timeout),
        "jit2": run_one(binary, ["--engine=jit"], code, {**base_env, "GUILE_JIT_THRESHOLD": "2"}, timeout),
    }
    sigs = [(r[0], r[1]) for r in runs.values()]
    all_ok = all(r[0] == 0 for r in runs.values()) and len(set(sigs)) == 1
    if not all_ok and gnu_oracle:
        gnu_env: Dict[str, str] = {}
        if "LTDL_LIBRARY_PATH" not in os.environ:
            gc = os.path.join(os.path.dirname(gnu_oracle), "guile-config")
            libdir = None
            if os.path.exists(gc):
                try:
                    p = subprocess.run([gc, "info", "libdir"], capture_output=True, text=True, timeout=5)
                    if p.returncode == 0 and p.stdout.strip():
                        libdir = p.stdout.strip()
                except Exception:
                    pass
            if not libdir and os.path.isdir("/opt/homebrew/lib"):
                libdir = "/opt/homebrew/lib"
            if libdir:
                gnu_env["LTDL_LIBRARY_PATH"] = libdir
        runs["gnu18"] = run_one(gnu_oracle, [], code, gnu_env, timeout)
    return all_ok, runs


def is_gnu_guile_18(path: str) -> bool:
    if not path or not os.path.exists(path):
        return False
    try:
        r = subprocess.run([path, "--version"], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=3)
        out = r.stdout + "\n" + r.stderr
        return r.returncode == 0 and ("Guile 1.8" in out) and ("guile_cpp" not in out)
    except Exception:
        return False


def main():
    ap = argparse.ArgumentParser(description="Differential fuzzer across Bytecode VM and ARM64 JIT")
    ap.add_argument("--binary", default=str(ROOT_DIR / "build" / "guile"))
    ap.add_argument("--seeds", type=int, default=200)
    ap.add_argument("--start-seed", type=int, default=0)
    ap.add_argument("--timeout", type=float, default=5.0)
    ap.add_argument("--gc-stress", action="store_true")
    ap.add_argument("--gc-verify", action="store_true")
    ap.add_argument("--gc-zeal", action="store_true")
    default_oracle = next(
        (c for c in ("/opt/homebrew/bin/guile", shutil.which("guile1.8"), shutil.which("guile")) if c and is_gnu_guile_18(c)),
        "",
    )
    ap.add_argument("--gnu-oracle", default=default_oracle)
    ap.add_argument("--out-dir", default=str(ROOT_DIR / "tests" / "fuzz-found"))
    ap.add_argument("--no-reduce", action="store_true")
    args = ap.parse_args()

    base_env: Dict[str, str] = {}
    if args.gc_stress:
        base_env["GUILE_GC_STRESS"] = "1"
    if args.gc_verify:
        base_env["GUILE_GC_VERIFY"] = "1"
    if args.gc_zeal:
        base_env["GUILE_GC_ZEAL"] = "1"

    gnu_oracle = args.gnu_oracle if (args.gnu_oracle and is_gnu_guile_18(args.gnu_oracle)) else None
    failures = 0

    for seed in range(args.start_seed, args.start_seed + args.seeds):
        prog = Gen(seed).generate()
        ok, runs = check_program(args.binary, prog, args.timeout, base_env, gnu_oracle)
        if not ok:
            failures += 1
            print(f"[DIVERGENCE] seed={seed}")
            for name, (rc, out, err) in runs.items():
                print(f"  {name:5s}: rc={rc} out={out.strip()!r} err={err.strip()[:120]!r}")

            minimized = prog
            if not args.no_reduce:
                def is_divergent(s: str) -> bool:
                    ok2, runs2 = check_program(args.binary, s, args.timeout, base_env, None)
                    if ok2:
                        return False
                    sigs2 = [(r[0], r[1]) for r in runs2.values()]
                    # Require actual inter-engine divergence (or crash signal rc < 0), not identical syntax/unbound error
                    return len(set(sigs2)) > 1 or any(r[0] < 0 for r in runs2.values())

                minimized = reduce_source(prog, is_divergent)
            h = hashlib.sha256(minimized.encode("utf-8")).hexdigest()[:12]
            out_dir = Path(args.out_dir)
            out_dir.mkdir(parents=True, exist_ok=True)
            scm_path = out_dir / f"fuzz-{seed}-{h}.scm"
            scm_path.write_text(minimized, encoding="utf-8")
            # Save VM output as reference
            vm_rc, vm_out, _ = run_one(args.binary, ["--engine=vm"], minimized, base_env, args.timeout)
            if vm_rc == 0:
                (out_dir / f"fuzz-{seed}-{h}.expected").write_text(vm_out, encoding="utf-8")
            print(f"  saved minimized repro -> {scm_path}")

    print(f"Fuzz summary: {args.seeds} seeds tested, {failures} divergences found.")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
