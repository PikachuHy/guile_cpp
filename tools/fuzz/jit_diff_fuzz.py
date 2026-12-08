#!/usr/bin/env python3
"""Parallel adversarial & grammar-based JIT differential fuzzer:
Compares 4+ execution tiers on every seed:
  - vm     : --engine=vm (bytecode interpreter)
  - jit_o0 : --engine=jit, GUILE_JIT_NO_OPT=1, GUILE_JIT_THRESHOLD=0 (lowering/codegen without IR opt passes)
  - jit    : --engine=jit, full IR opts + GUILE_JIT_VERIFY_IR=1 + GUILE_GC_VERIFY=1
  - jit0   : --engine=jit, GUILE_JIT_THRESHOLD=0, full IR opts + GUILE_JIT_VERIFY_IR=1 + GUILE_GC_VERIFY=1
  - zeal   : periodic GUILE_GC_ZEAL=1 + GUILE_GC_VERIFY=1 + GUILE_JIT_THRESHOLD=0
"""

import argparse
import concurrent.futures
import hashlib
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import Dict, List, Tuple

SCRIPT_DIR = Path(__file__).resolve().parent
ROOT_DIR = SCRIPT_DIR.parent.parent
sys.path.insert(0, str(SCRIPT_DIR))

from gen import Gen
from grammar_gen import GrammarGen


def run_one(binary: str, extra_args: List[str], path: str, env_overrides: Dict[str, str], timeout: float) -> Tuple[int, str, str]:
    env = os.environ.copy()
    env.update(env_overrides)
    try:
        proc = subprocess.run(
            [binary, *extra_args, "-q", "-s", path],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            timeout=timeout,
            env=env,
        )
        return proc.returncode, proc.stdout, proc.stderr
    except subprocess.TimeoutExpired:
        return -999, "", "TIMEOUT"


def classify_divergence(runs: Dict[str, Tuple[int, str, str]]) -> str:
    vm_sig = (runs["vm"][0], runs["vm"][1])
    o0_sig = (runs["jit_o0"][0], runs["jit_o0"][1]) if "jit_o0" in runs else vm_sig
    jit_sig = (runs["jit"][0], runs["jit"][1])
    jit0_sig = (runs["jit0"][0], runs["jit0"][1])
    if any("FATAL" in (r[1] + r[2]) for r in runs.values()):
        return "FATAL/VERIFIER"
    if vm_sig == o0_sig and (jit_sig != vm_sig or jit0_sig != vm_sig):
        return "OPT-PASS BUG (vm==jit_o0 != jit_opt)"
    if vm_sig != o0_sig:
        return "LOWERING/CODEGEN BUG (vm != jit_o0)"
    if "zeal" in runs and (runs["zeal"][0], runs["zeal"][1]) != vm_sig:
        return "GC/ROOTING BUG (zeal mismatch)"
    return "DIVERGENCE"


def check_seed(
    binary: str,
    seed: int,
    timeout: float,
    zeal_every: int,
    verify_ir: bool,
    gen_mode: str,
    check_o0: bool,
) -> Tuple[int, str, bool, str, str, Dict[str, Tuple[int, str, str]]]:
    if gen_mode == "scenarios":
        kind = "scenarios"
        code = Gen(seed).generate()
    elif gen_mode == "grammar":
        kind = "grammar"
        code = GrammarGen(seed, r5rs_only=False).generate()
    else:
        if seed % 2 == 0:
            kind = "scenarios"
            code = Gen(seed).generate()
        else:
            kind = "grammar"
            code = GrammarGen(seed, r5rs_only=False).generate()

    with tempfile.NamedTemporaryFile("w", suffix=".scm", delete=False) as tf:
        tf.write(code)
        tmp_path = tf.name
    try:
        jit_env = {"GUILE_GC_VERIFY": "1"}
        if verify_ir:
            jit_env["GUILE_JIT_VERIFY_IR"] = "1"
        runs: Dict[str, Tuple[int, str, str]] = {
            "vm": run_one(binary, ["--engine=vm"], tmp_path, {}, timeout),
        }
        if check_o0:
            runs["jit_o0"] = run_one(
                binary, ["--engine=jit"], tmp_path,
                {**jit_env, "GUILE_JIT_THRESHOLD": "0", "GUILE_JIT_NO_OPT": "1"},
                timeout,
            )
        runs["jit"] = run_one(binary, ["--engine=jit"], tmp_path, jit_env, timeout)
        runs["jit0"] = run_one(
            binary, ["--engine=jit"], tmp_path,
            {**jit_env, "GUILE_JIT_THRESHOLD": "0"},
            timeout,
        )
        if zeal_every > 0 and (seed % zeal_every == 0):
            runs["zeal"] = run_one(
                binary, ["--engine=jit"], tmp_path,
                {**jit_env, "GUILE_JIT_THRESHOLD": "0", "GUILE_GC_ZEAL": "1"},
                timeout * 2.0,
            )
        sigs = [(r[0], r[1]) for r in runs.values()]
        has_fatal = any("FATAL" in (r[1] + r[2]) for r in runs.values())
        ok = (not has_fatal) and all(r[0] == 0 for r in runs.values()) and len(set(sigs)) == 1
        cat = "OK" if ok else classify_divergence(runs)
        return seed, kind, ok, cat, code, runs
    finally:
        try:
            os.unlink(tmp_path)
        except OSError:
            pass


def main() -> None:
    ap = argparse.ArgumentParser(description="Parallel adversarial & grammar JIT pass differential fuzzer")
    ap.add_argument("--binary", default=str(ROOT_DIR / "build" / "guile"))
    ap.add_argument("--seeds", type=int, default=300)
    ap.add_argument("--start-seed", type=int, default=1000)
    ap.add_argument("--workers", type=int, default=min(8, os.cpu_count() or 4))
    ap.add_argument("--timeout", type=float, default=8.0)
    ap.add_argument("--zeal-every", type=int, default=10)
    ap.add_argument("--generator", choices=["both", "scenarios", "grammar"], default="both")
    ap.add_argument("--no-o0", action="store_true", help="Skip JIT-O0 (GUILE_JIT_NO_OPT=1) comparison")
    ap.add_argument("--no-verify-ir", action="store_true")
    ap.add_argument("--out-dir", default=str(ROOT_DIR / "tests" / "fuzz-found"))
    args = ap.parse_args()

    t0 = time.perf_counter()
    failures = 0
    verify_ir = not args.no_verify_ir
    check_o0 = not args.no_o0
    seeds = list(range(args.start_seed, args.start_seed + args.seeds))

    with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as ex:
        futs = [
            ex.submit(check_seed, args.binary, s, args.timeout, args.zeal_every, verify_ir, args.generator, check_o0)
            for s in seeds
        ]
        for fut in concurrent.futures.as_completed(futs):
            seed, kind, ok, cat, code, runs = fut.result()
            if not ok:
                failures += 1
                print(f"[{cat}] seed={seed} kind={kind}", flush=True)
                for name, (rc, out, err) in runs.items():
                    print(f"  {name:6s}: rc={rc} out={out.strip()[:140]!r} err={err.strip()[:140]!r}", flush=True)
                out_dir = Path(args.out_dir)
                out_dir.mkdir(parents=True, exist_ok=True)
                h = hashlib.sha256(code.encode("utf-8")).hexdigest()[:12]
                scm_path = out_dir / f"jitdiff-{kind}-{seed}-{h}.scm"
                scm_path.write_text(code, encoding="utf-8")
                print(f"  saved repro -> {scm_path}", flush=True)

    dt = time.perf_counter() - t0
    print(
        f"JIT Diff Fuzz ({args.generator}, o0={check_o0}): {args.seeds} seeds "
        f"({args.workers} workers, zeal_every={args.zeal_every}, verify_ir={verify_ir}) "
        f"in {dt:.1f}s -> {failures} divergences.",
        flush=True,
    )
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
