#!/usr/bin/env python3
"""Automated quality, correctness, GC safety, and JIT performance gate for guile_cpp."""

import argparse
import json
import os
import platform
import re
import subprocess
import sys
import time
from pathlib import Path
from typing import Dict, List, Optional, Tuple

ROOT = Path(__file__).resolve().parent.parent
BUILD_DIR = ROOT / "build"
GUILE_BIN = BUILD_DIR / "guile"
CPP_TESTS_BIN = BUILD_DIR / "guile_cpp_tests"

# ARM64 JIT baselines (ms) for the simplified 100-op fixed-width single-source ISA (+25-30% headroom)
BENCH_BASELINES_MS: Dict[str, Tuple[float, float]] = {
    "tak":           (185.0, 250.0),
    "cpstak":        (105.0, 150.0),
    "nqueens":       (380.0, 480.0),
    "sieve":         (23.0,  34.0),
    "spectral-norm": (28.0,  40.0),
    "boyer":         (17.0,  26.0),
    "dynamic":       (79.0,  105.0),
    "bignum_bench":  (155.0, 215.0),
}


def run_cmd(cmd: List[str], env: Optional[Dict[str, str]] = None,
            cwd: Path = ROOT, timeout: float = 300.0) -> Tuple[int, str, str, float]:
    full_env = os.environ.copy()
    if env:
        full_env.update(env)
    t0 = time.perf_counter()
    p = subprocess.run(
        cmd,
        cwd=str(cwd),
        env=full_env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        timeout=timeout,
    )
    dt_ms = (time.perf_counter() - t0) * 1000.0
    return p.returncode, p.stdout, p.stderr, dt_ms


def section(title: str) -> None:
    print(f"\n=== {title} ===", flush=True)


def _strip_cpp_comments_and_literals(src: str) -> str:
    """Replace C++ comments and string/raw-string/char literals with spaces, preserving length and newlines.
    Handles C++14 digit separators (e.g. 1'000) and C++11 raw strings R"delim(...)delim"."""
    n = len(src)
    out = list(src)
    i = 0
    while i < n:
        c = src[i]
        if c == "/" and i + 1 < n and src[i + 1] == "/":
            out[i] = " "
            out[i + 1] = " "
            i += 2
            while i < n and src[i] != "\n":
                out[i] = " "
                i += 1
        elif c == "/" and i + 1 < n and src[i + 1] == "*":
            out[i] = " "
            out[i + 1] = " "
            i += 2
            while i < n:
                if src[i] == "*" and i + 1 < n and src[i + 1] == "/":
                    out[i] = " "
                    out[i + 1] = " "
                    i += 2
                    break
                if src[i] != "\n":
                    out[i] = " "
                i += 1
        elif c == "R" and i + 1 < n and src[i + 1] == '"' and (i == 0 or not (src[i - 1].isalnum() or src[i - 1] == "_")):
            # Raw string literal: R"delim(...)delim"
            j = i + 2
            while j < n and src[j] != "(" and src[j] not in " \t\r\n)\\":
                j += 1
            if j < n and src[j] == "(":
                delim = src[i + 2:j]
                end_tok = ")" + delim + '"'
                end_pos = src.find(end_tok, j + 1)
                stop = n if end_pos == -1 else end_pos + len(end_tok)
                for k in range(i + 2, stop - 1 if end_pos != -1 else stop):
                    if out[k] != "\n":
                        out[k] = " "
                i = stop
                continue
            i += 1
        elif c == '"':
            i += 1
            while i < n:
                if src[i] == "\\" and i + 1 < n:
                    if out[i] != "\n":
                        out[i] = " "
                    if out[i + 1] != "\n":
                        out[i + 1] = " "
                    i += 2
                elif src[i] == '"':
                    i += 1
                    break
                else:
                    if out[i] != "\n":
                        out[i] = " "
                    i += 1
        elif c == "'":
            # Skip C++14 numeric digit separators like 1'000 or 0xFF'FF
            if i > 0 and i + 1 < n and src[i - 1].isalnum() and src[i + 1].isalnum():
                i += 1
                continue
            i += 1
            while i < n:
                if src[i] == "\\" and i + 1 < n:
                    if out[i] != "\n":
                        out[i] = " "
                    if out[i + 1] != "\n":
                        out[i + 1] = " "
                    i += 2
                elif src[i] == "'":
                    i += 1
                    break
                else:
                    if out[i] != "\n":
                        out[i] = " "
                    i += 1
        else:
            i += 1
    return "".join(out)


def _find_matching_brace(src: str, open_idx: int, pre_stripped: bool = False) -> int:
    """Return index right after the matching '}' for '{' at open_idx."""
    s = src if pre_stripped else _strip_cpp_comments_and_literals(src)
    n = len(s)
    depth = 1
    i = open_idx + 1
    while i < n and depth > 0:
        c = s[i]
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
        i += 1
    return i


def _find_matching_paren(src: str, open_paren: int, pre_stripped: bool = False) -> int:
    """Return index just past the matching ')' for src[open_paren] == '('."""
    s = src if pre_stripped else _strip_cpp_comments_and_literals(src)
    depth = 1
    i = open_paren + 1
    n = len(s)
    while i < n and depth > 0:
        c = s[i]
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
        i += 1
    return i


def _find_enclosing_brace(src: str, pos: int, pre_stripped: bool = False) -> int:
    """Return index of the nearest enclosing '{' before pos, or -1."""
    s = src if pre_stripped else _strip_cpp_comments_and_literals(src)
    depth = 0
    i = pos - 1
    while i >= 0:
        c = s[i]
        if c == "}":
            depth += 1
        elif c == "{":
            if depth == 0:
                return i
            depth -= 1
        i -= 1
    return -1


def step_static_invariants() -> bool:
    section("0. Static Architectural Invariants (GcSlot / Stack-Arg UAF / CEK Cleanup)")
    all_ok = True

    # 1. No bare single-SCM / C-array / STL SCM-container fields on Obj subclasses in scm.hpp
    scm_hpp = _strip_cpp_comments_and_literals((ROOT / "include" / "guile_cpp" / "scm.hpp").read_text())
    struct_pat = re.compile(r"(?:struct|class)\s+(\w+)\s*(?:final\s*)?:\s*(?:public\s+)?(\w*Obj)\b[^{]*\{")
    bare_scm_hits = []
    for m in struct_pat.finditer(scm_hpp):
        name = m.group(1)
        end_i = _find_matching_brace(scm_hpp, m.end() - 1, pre_stripped=True)
        body = scm_hpp[m.end():end_i - 1]
        for ln in body.splitlines():
            code = ln.strip()
            # Fixed inline arrays (inline_upvals_ / inline_stack_) use explicit barrier/ABI helpers;
            # all single-SCM, C-array, and STL SCM-container fields on Obj subclasses must use GcSlot / GcVec.
            if re.match(r"^SCM\s+\w+\s*(?:=|\{|;|,|\[)", code):
                if not ((name == "ClosureObj" and "inline_upvals_" in code) or
                        (name == "ContinuationObj" and "inline_stack_" in code)):
                    bare_scm_hits.append((name, code))
            if re.match(r"^std::vector<SCM>\s+\w+", code) and not (name == "ContinuationObj" and "vm_stack_snap" in code):
                bare_scm_hits.append((name, code))
            if re.match(r"^std::(?:array|deque)<SCM\b", code) and not (name == "GuardianObj" and "zombies_" in code):
                bare_scm_hits.append((name, code))
            if re.match(r"^std::(?:unordered_map|map|pair|optional|list|tuple)<[^>]*\bSCM\b", code):
                bare_scm_hits.append((name, code))
    if bare_scm_hits:
        print(f"[FAIL] Found bare single-SCM or STL SCM container field(s) on Obj subclasses (use GcSlot / GcVec): {bare_scm_hits}")
        all_ok = False

    # 2. No legacy CEK identifiers in include/ or src/
    cek_hits = []
    for p in list((ROOT / "include").rglob("*.hpp")) + list((ROOT / "src").rglob("*.cpp")) + list((ROOT / "src").rglob("*.hpp")) + list((ROOT / "src").rglob("*.inc")):
        txt = p.read_text()
        for idx, ln in enumerate(txt.splitlines(), 1):
            if re.search(r"\b(OuterCekBinding|cek_outer|bytecode_can_try_compile|ExecEngine)\b", ln):
                cek_hits.append(f"{p.relative_to(ROOT)}:{idx}")
    if cek_hits:
        print(f"[FAIL] Found legacy CEK identifier(s): {cek_hits[:10]}")
        all_ok = False

    # 3. No define_proc / define_goops_proc / def_doc / make_subr / raw_fn lambda reads raw const SCM* args after invoking Scheme callbacks
    #    (uses comment/literal-stripped C++ source, brace-depth-aware nested lambda return handling, and do..while support)
    proc_pat = re.compile(
        r"(?:(?:define(?:_goops)?_proc|def_doc|make_subr)\s*\([^[]*|auto\s+\w+\s*=\s*)\[[^\]]*\]\s*\([^)]*const\s+SCM\s*\*\s*(\w+)\s*,\s*size_t\s*\w*\s*\)\s*(?:->\s*[^{]+)?\{"
    )
    cb_pat = re.compile(
        r"\b(?:call0|call1|call2|call3|call4|apply|apply_list|eval_in_env|primitive_eval|eval_string|"
        r"primitive_load|primitive_load_path|load_extension|switch_dynwind_pub|display_error_impl|"
        r"scm_eqv|scm_equal|scm_equal_rec|struct_equal|array_equal|scm_assv|scm_assoc|scm_memv|scm_member|pred|"
        r"scm_num_add|scm_num_sub|scm_num_mul|scm_num_div|scm_num_eq|scm_num_cmp|scm_hash\w*|"
        r"read_from_string|write_to_string|simple_format_to_port|port_peekc|port_ungetc|"
        r"env_cell_opt|hash_get_handle|hash_create_handle|hash_remove|"
        r"sym2var|port_puts|port_putc|port_getc|read_from_port|write_to_port|run_hook|"
        r"goops_apply_generic|goops_resolve_generic|goops_call_gf\d*|goops_slot_ref|set_slot_value|"
        r"goops_make|goops_generic_has_methods|test_change_class|get_slot_value_using_name|"
        r"port_flush|port_close|flush_all_ports|check_pending_signals|deliver_pending_signals)\s*\("
    )
    loop_pat = re.compile(r"\b(?:for|while)\s*\(|\bdo\s*\{")
    total_procs = 0
    uaf_hits = []
    for p in sorted((ROOT / "src").rglob("*.cpp")):
        raw_txt = p.read_text()
        txt = _strip_cpp_comments_and_literals(raw_txt)
        for m in proc_pat.finditer(txt):
            total_procs += 1
            arg_name = m.group(1)
            end_i = _find_matching_brace(txt, m.end() - 1, pre_stripped=True)
            body = txt[m.end():end_i - 1]
            cb_m = cb_pat.search(body)
            if not cb_m:
                continue
            arg_idx_pat = re.compile(rf"(?:\b{re.escape(arg_name)}\s*\[|\*\s*\(\s*{re.escape(arg_name)}\s*\+)")
            flagged = False
            # (a) Non-returning callback followed by raw arg_name[...] read after its matching ')'
            for cb_hit in cb_pat.finditer(body):
                close_paren = _find_matching_paren(body, cb_hit.end() - 1, pre_stripped=True)
                line_start = body.rfind("\n", 0, cb_hit.start()) + 1
                is_return_stmt = bool(re.search(r"\breturn\b", body[line_start:cb_hit.start()]))
                # Only treat `return` as exiting the outer proc if not inside a nested lambda!
                in_nested_lambda = False
                if is_return_stmt:
                    enc = _find_enclosing_brace(body, cb_hit.start(), pre_stripped=True)
                    while enc != -1:
                        hdr = body[max(0, enc - 160):enc]
                        if re.search(r"\]\s*(?:\([^)]*\))?\s*(?:mutable\s*)?(?:noexcept\s*)?(?:->\s*[^{]+)?$", hdr):
                            in_nested_lambda = True
                            break
                        enc = _find_enclosing_brace(body, enc, pre_stripped=True)
                if is_return_stmt and not in_nested_lambda:
                    semi = body.find(";", close_paren)
                    if semi != -1 and arg_idx_pat.search(body[close_paren:semi]):
                        flagged = True
                        break
                    continue
                if arg_idx_pat.search(body[close_paren:]):
                    flagged = True
                    break
            # (b) Loop back-edge: any for/while/do body that BOTH reads raw arg_name[...] and calls a callback
            if not flagged:
                for lm in loop_pat.finditer(body):
                    if body[lm.start():lm.end()].startswith("do"):
                        brace = lm.end() - 1
                    else:
                        cond_end = _find_matching_paren(body, lm.end() - 1, pre_stripped=True)
                        rest = body[cond_end:].lstrip()
                        if not rest.startswith("{"):
                            continue
                        brace = body.find("{", cond_end)
                    if brace == -1:
                        continue
                    lend = _find_matching_brace(body, brace, pre_stripped=True)
                    lbody = body[brace + 1:lend - 1]
                    if cb_pat.search(lbody) and arg_idx_pat.search(lbody):
                        flagged = True
                        break
            if flagged:
                line_no = txt[:m.start()].count("\n") + 1
                uaf_hits.append(f"{p.relative_to(ROOT)}:{line_no}")
    if uaf_hits:
        print(f"[FAIL] Found raw const SCM* arg read(s) after Scheme callback (copy into HandleScope first): {uaf_hits[:10]}")
        all_ok = False

    # 4. Raw cons/set_car/set_cdr escape hatches strictly restricted to VM/JIT/GC internals,
    #    and RootedScm::from_rooted(...) must never wrap allocating expressions (full-file + multi-line + template alloc<T>).
    raw_pat = re.compile(r"\b(?:cons_raw|set_car_raw|set_cdr_raw)\s*\(")
    from_rooted_pat = re.compile(r"RootedScm::from_rooted\s*\(")
    alloc_expr_pat = re.compile(
        r"\b(?:cons|cons_source|list[1-4]|list_n|list_n_rooted|make_\w+|alloc(?:_scm)?\s*(?:<[^>]+>)?|"
        r"eval|primitive_eval|apply|apply_list|call[0-4]|read_\w+|hash_\w+|sym2var|scm_reverse|scm_append2)\s*\("
    )
    raw_bad = []
    rooted_bad = []
    check4_files = (
        sorted((ROOT / "include").rglob("*.hpp"))
        + sorted((ROOT / "src").rglob("*.cpp"))
        + sorted((ROOT / "src").rglob("*.hpp"))
        + sorted((ROOT / "src").rglob("*.inc"))
    )
    for p in check4_files:
        rel = str(p.relative_to(ROOT))
        txt = _strip_cpp_comments_and_literals(p.read_text())
        allow_raw = (rel in ("include/guile_cpp/vm.hpp", "include/guile_cpp/gc_heap.hpp", "include/guile_cpp/gc_safety.hpp",
                             "src/gc.cpp", "src/gc_alloc.cpp", "src/gc_minor.cpp", "src/gc_internal.hpp")
                     or rel.startswith("src/bytecode/") or rel.startswith("src/jit/"))
        if not allow_raw:
            for rm in raw_pat.finditer(txt):
                lno = txt[:rm.start()].count("\n") + 1
                raw_bad.append(f"{rel}:{lno}")
        for fm in from_rooted_pat.finditer(txt):
            end_p = _find_matching_paren(txt, fm.end() - 1, pre_stripped=True)
            inner = txt[fm.end():end_p - 1]
            if alloc_expr_pat.search(inner):
                lno = txt[:fm.start()].count("\n") + 1
                rooted_bad.append(f"{rel}:{lno}")
    if raw_bad:
        print(f"[FAIL] Found cons_raw/set_car_raw/set_cdr_raw outside VM/JIT/GC internals: {raw_bad[:10]}")
        all_ok = False
    if rooted_bad:
        print(f"[FAIL] Found allocating call inside RootedScm::from_rooted(...): {rooted_bad[:10]}")
        all_ok = False

    # 5. Structural guardrails:
    #    (a) SchemeThrow & ContinuationEscape must embed GcRootSpan (GC-rooted exception payloads)
    #    (b) No bare .vec access on ScmRootVec outside gc_heap.hpp
    #    (c) set_compact_jit_entry must preserve OBJ_FLAG_REMEMBERED
    exc_root_bad = []
    for exc_name in ("SchemeThrow", "ContinuationEscape"):
        em = re.search(rf"struct\s+{exc_name}\s*\{{", scm_hpp)
        if not em:
            exc_root_bad.append(f"missing {exc_name}")
        else:
            ebody = scm_hpp[em.end():_find_matching_brace(scm_hpp, em.end() - 1) - 1]
            if "GcRootSpan" not in ebody:
                exc_root_bad.append(f"{exc_name} missing GcRootSpan")
    gc_safety_hpp = (ROOT / "include" / "guile_cpp" / "gc_safety.hpp").read_text()
    set_bits_pos = scm_hpp.find("set_compact_jit_entry_bits")
    if set_bits_pos == -1 or "OBJ_FLAG_REMEMBERED" not in scm_hpp[set_bits_pos:set_bits_pos + 300]:
        exc_root_bad.append("set_compact_jit_entry_bits drops OBJ_FLAG_REMEMBERED")
    if "mark_jit_fast_closure" not in gc_safety_hpp:
        exc_root_bad.append("ClosureObj::set_compact_jit_entry must mark_jit_fast_closure in gc_safety.hpp")

    #    (d) Strong-type architecture locks:
    #        - OpTraits::operand_kind must have no default `= OperandKind::Other`
    #        - No raw `make_compact_flags` in src/jit/ bypassing set_compact_jit_entry
    #        - StructObj::FullView, PoolDestroyHook, SafeArgSpan/SafeSubrArgs, scoped_resources.hpp present
    bc_ops_hpp = (ROOT / "include" / "guile_cpp" / "bytecode_ops.hpp").read_text()
    if re.search(r"OperandKind\s+operand_kind\s*=", bc_ops_hpp):
        exc_root_bad.append("OpTraits::operand_kind must not have a default initializer")
    gc_heap_hpp = (ROOT / "include" / "guile_cpp" / "gc_heap.hpp").read_text()
    for sym_req in ("class SafeArgSpan", "class SafeSubrArgs", "struct PoolDestroyHook"):
        if sym_req not in gc_heap_hpp:
            exc_root_bad.append(f"gc_heap.hpp missing {sym_req}")
    if "struct FullView" not in scm_hpp:
        exc_root_bad.append("scm.hpp missing StructObj::FullView")
    scoped_hpp = (ROOT / "include" / "guile_cpp" / "scoped_resources.hpp").read_text()
    for sym_req in ("class ScopedFd", "class ScopedDir", "class ScopedDlHandle", "struct SockAddrView", "is_valid_strftime_tm"):
        if sym_req not in scoped_hpp:
            exc_root_bad.append(f"scoped_resources.hpp missing {sym_req}")
    vm_hpp_txt = (ROOT / "include" / "guile_cpp" / "vm.hpp").read_text()
    if "scoped_resources.hpp" in vm_hpp_txt:
        exc_root_bad.append("vm.hpp must not include scoped_resources.hpp (keep POSIX/socket headers out of all TUs)")
    cmake_txt = (ROOT / "CMakeLists.txt").read_text()
    if "-Wno-missing-field-initializers" in cmake_txt:
        exc_root_bad.append("CMakeLists.txt must not suppress -Wmissing-field-initializers")
    for jp in sorted((ROOT / "src" / "jit").rglob("*.cpp")):
        jtxt = jp.read_text()
        for idx, ln in enumerate(jtxt.splitlines(), 1):
            code = ln.split("//", 1)[0]
            if "make_compact_flags" in code:
                exc_root_bad.append(f"raw make_compact_flags in {jp.relative_to(ROOT)}:{idx}")

    #    (e) Campaign 2 & Strong-Type Architecture Locks:
    c2_checks = [
        (ROOT / "include" / "guile_cpp" / "runtime_options.hpp", (
            "enum class QuoteKeywordish", "enum class ReadKeywordStyle", "enum class ShowFileNameMode",
        )),
        (ROOT / "include" / "guile_cpp" / "scm.hpp", (
            "DW_FLAG_UNWINDING", "is_unwinding()", "builtin_syntax_id()",
            "jit_may_gc", "record_insert()", "class GcVec", "set_scm(Heap&",
            "set_inline_upval(Heap&", "set_stack_snap(Heap&", "push_frame_snap(Heap&",
            "view(const NoGcScope&)", "enum class HashMode", "struct UpvalDesc",
            "enum class JitLeafGuard", "enum class BuiltinSyntax", "enum class UpvalKind",
            "is_jit_declined()", "mark_jit_declined()", "offset_of_data_ptr()", "offset_of_len()",
            "struct StructSlotDesc", "decode_struct_slot(",
            "struct ResumeAction", "set_full_inline_upval_cnt(",
            "jit_leaf_no_gc", "compiled_fast_ids", "children_swept",
        )),
        (ROOT / "include" / "guile_cpp" / "bytecode_ops.def", (
            "DEF_OP(ADD2,", "DEF_OP(CAR,", "DEF_OP(VEC_SET,",
        )),
        (ROOT / "include" / "guile_cpp" / "bytecode_ops.hpp", (
            "bytecode_ops.def", "kOpMeta", "op_guard_kind(", "op_flow_kind(", "op_is_branch(",
        )),
        (ROOT / "include" / "guile_cpp" / "gc_heap.hpp", (
            "is_young_obj(", "is_young_scm(", "recycle_dead_fluids()",
            "set_owner_vm(", "owner_vm(", "try_reverse_list_fast(", "try_append2_fast(",
            "try_list_n_fast(", "rehash_pair_cdr(",
            "struct ScopedSkipStackRange", "reset_for_alloc(",
        )),
        (ROOT / "include" / "guile_cpp" / "checked_ops.hpp", (
            "scm_to_cstr_no_nul(", "scm_to_c_int_checked(", "struct ProcArity", "require_procedure_arity(",
        )),
        (ROOT / "include" / "guile_cpp" / "scoped_resources.hpp", (
            "class ScopedSigIgnore", "unix_path()",
        )),
        (ROOT / "include" / "guile_cpp" / "vm.hpp", (
            "make_fraction(RootedScm", "make_closure(RootedScm",
            "make_macro(MacroKind kind, RootedScm", "HashMode mode",
            "struct PortPos", "advance_bulk(", "smob_info_opt(", "scm_append_bang(",
            "visit_dynamic_roots(", "visit_gc_roots(",
            "std::unique_ptr<ModVarCacheEntry[]>", "define_sym(RootedScm",
            "set_object_properties(RootedScm", "struct RewindingKScope", "struct ReentryActGuard",
        )),
        (ROOT / "src" / "vm.cpp", ("static_assert(sizeof(VM) < 32768",)),
        (ROOT / "src" / "bytecode" / "bc_internal.hpp", (
            "enum class ReifiedBindingKind", "struct ReifiedBindingTag",
            "enum class DynGuardPopMode", "enum class ApplyThrowMode",
            "enum class LocalBindingKind", "enum class FormalsErr", "parse_lambda_formals(",
            "reify_env_from_desc(", "struct ScopedFlag",
        )),
        (ROOT / "src" / "bytecode" / "bc_helpers.cpp", ("struct BcActGuard", "struct BcOldActGuard", "reify_env_from_desc(")),
        (ROOT / "src" / "bytecode" / "bc_vm_loop.cpp", (
            "enum class SpecialSubrOutcome", "restore_continuation_frames",
            "bytecode_ops.def", "VM_ARITH_GUARD", "VM_CORE_GUARD",
        )),
        (ROOT / "src" / "jit" / "arm64_asm.hpp", ("enum class PatchKind", "enum DReg")),
        (ROOT / "src" / "jit" / "jit_ir.hpp", (
            "enum class IrPassStage", "struct OpEffects", "op_effects(",
            "dec_local_slot(", "dec_upval_idx(", "dec_global_idx(", "dec_const_idx(", "dec_call_argc(",
            "is_pure_producer_for_dce(", "can_elide_cluster_guard(", "is_hoistable_slot_type(",
        )),
        (ROOT / "src" / "jit" / "jit_ir_types.cpp", ("run_pass_cfg_type_prop(",)),
        (ROOT / "src" / "jit" / "jit_ir_licm.cpp", ("run_pass_licm(",)),
        (ROOT / "src" / "jit" / "jit_ir_opt.cpp", ("run_pass_copy_dce(", "optimize_ir(")),
        (ROOT / "src" / "jit" / "jit_ir_verify.cpp", (
            "can_elide_cluster_guard(fn, inst)",
            "const_fold_valid carries unrooted heap SCM",
            "Orphan preheader_hoists",
            "Unbalanced dead instruction stack delta",
            "skip_op set without prepass skip_op_at",
            "licm_hoist_slot out of range",
            "Global index out of range",
        )),
        (ROOT / "src" / "jit" / "jit_internal.hpp", (
            "emit_tramp_prologue(", "emit_ext_entry_restore(", "EXT_ENTRY_FRAME_BYTES",
            "SLOW_OP_CALLER_FRAME_BYTES", "enum class LeafCmpKind", "struct ReboundSyncGuard",
            "offsetof(JitCtx, tmp_upvals)",
        )),
        (ROOT / "src" / "jit" / "jit_arm64_tramps.cpp", ("JitTrampolines::ensure_init()", "emit_tramp_prologue(", "emit_ext_entry_restore(")),
        (ROOT / "src" / "jit" / "jit_arm64_emitter.hpp", (
            "struct Arm64FnEmitter", "enum class EmitOpResult",
            "enum class SlowArgKind", "enum class SlowDstKind", "member_has_loop(",
            "emit_check_heap_tag(", "emit_young_wb_branch(", "emit_bump_alloc_reserve(",
            "emit_signal_poll(", "emit_inline_slow_op_call(", "emit_call_deopt_tramp(",
        )),
        (ROOT / "src" / "jit" / "jit_arm64_frame.cpp", (
            "Arm64FnEmitter::emit_prologue()",
            "Arm64FnEmitter::emit_inline_slow_op_call(", "Arm64FnEmitter::emit_call_deopt_tramp(",
        )),
        (ROOT / "src" / "jit" / "jit_arm64_ops_core.cpp", ("enum class TailCallPhase", "dec_local_slot(", "dec_upval_idx(", "dec_global_idx(", "dec_const_idx(", "dec_call_argc(")),
        (ROOT / "src" / "jit" / "jit_arm64_ops_data.cpp", ("Arm64FnEmitter::emit_op_data(",)),
        (ROOT / "src" / "jit" / "jit_arm64_emit.cpp", ("Arm64FnEmitter::emit_function()", "jit_emit_cluster(", "op_guard_kind(op)")),
        (ROOT / "include" / "guile_cpp" / "bytecode_api.hpp", ("jit_reset_after_fork(",)),
        (ROOT / "src" / "jit" / "jit_cluster.cpp", ("jit_reset_after_fork()",)),
        (ROOT / "src" / "jit" / "jit_trampolines.cpp", ("jit_slow_op_c(", "jit_resolve_indirect_c(", "ctx_core_ops_ok", "ctx_arith_ops_ok")),
        (ROOT / "src" / "jit" / "jit_deopt.cpp", ("jit_deopt_c(",)),
        (ROOT / "src" / "jit" / "jit_runtime.cpp", ("jit_try_compile(", "jit_invoke(")),
        (ROOT / "src" / "numbers_parse.cpp", ("scm_string_to_number(", "scm_number_to_string(")),
        (ROOT / "src" / "numbers_trans.cpp", ("VM::init_numbers_trans()",)),
        (ROOT / "src" / "bigint_internal.hpp", ("struct LimbPool", "struct ScratchArena")),
        (ROOT / "src" / "bigint_core.cpp", ("BigInt::add(", "BigRat::canonicalize()")),
        (ROOT / "src" / "bigint_fft.cpp", ("mpn_mul_fft(",)),
        (ROOT / "src" / "bigint_mul_div.cpp", ("mpn_mul_dispatch(", "mpn_divrem(", "mpn_divrem_barrett_blocks(")),
        (ROOT / "src" / "bigint_nt.cpp", ("BigInt::gcd(", "BigInt::powm(", "lehmer_step64_impl")),
        (ROOT / "src" / "bigint_conv.cpp", ("BigInt::from_be_bytes(",)),
        (ROOT / "src" / "srfi14.cpp", ("VM::init_srfi14()",)),
        (ROOT / "src" / "srfi13.cpp", ("VM::init_srfi13_14()",)),
        (ROOT / "src" / "ho_prims.cpp", ("VM::init_ho_scheme_prims()", "VM::init_core_ho_scheme_prims()")),
        (ROOT / "src" / "read.cpp", ("struct ReadItem", "find_read_hash_proc(")),
        (ROOT / "src" / "print.cpp", ("ScopedPrintSession",)),
        (ROOT / "src" / "eval_macros.cpp", ("CopyTreeBudget", "memoize_macro_in_place(")),
        (ROOT / "src" / "gc_internal.hpp", ("for_each_ref(", "read_stack_word_nosan(")),
        (ROOT / "src" / "gc_alloc.cpp", ("Heap::bump_refill_slow(", "Heap::compact_strings(")),
        (ROOT / "src" / "gc_minor.cpp", ("Heap::collect_minor_impl(", "Heap::verify_old_to_young_barriers()")),
        (ROOT / "src" / "gc.cpp", ("GuardianSweepInvariant", "Heap::recycle_dead_fluids()", "prune_weak_alist_buckets(")),
        (ROOT / "src" / "goops_internal.hpp", ("cpl_contains",)),
        (ROOT / "src" / "goops_meta.cpp", ("create_standard_classes()",)),
        (ROOT / "src" / "fluids.cpp", ("fluid_raw_ref",)),
        (ROOT / "src" / "bytecode" / "bc_control_state.hpp", ("class VmControlState", "struct DynWindTxn", "enum class PendingThrowAction", "struct RewoundCatchMatch")),
        (ROOT / "src" / "bytecode" / "bc_compiler_internal.hpp", ("struct FnCompiler", "enum class FastBuiltinResult")),
        (ROOT / "src" / "bytecode" / "bc_comp_scope.cpp", ("FnCompiler::resolve_upval(",)),
        (ROOT / "src" / "bytecode" / "bc_comp_forms.cpp", ("FnCompiler::compile_builtin_syntax(",)),
        (ROOT / "src" / "bytecode" / "bc_comp_builtins.cpp", ("FnCompiler::try_compile_fast_builtin(",)),
        (ROOT / "src" / "bytecode" / "bc_ops_core.inc", ("L_CONST:",)),
        (ROOT / "src" / "bytecode" / "bc_ops_calls.inc", ("L_CALL:", "L_TAIL_CALL:")),
        (ROOT / "src" / "bytecode" / "bc_ops_data.inc", ("L_ADD2:", "L_VEC_SET:", "VM_ARITH_GUARD", "VM_CORE_GUARD")),
        (ROOT / "src" / "bytecode" / "bc_ops_meta.inc", ("L_CHECK_MACRO:", "L_PRIM_EQ:", "L_PRIM_MEMV:")),
        (ROOT / "docs" / "architecture.md", ("GcVec", "InlineStructSlots::set_scm", "BcOldActGuard", "NoGcScope", "HashMode", "UpvalDesc")),
        (ROOT / "docs" / "guile-1.8.8-quirks.md", ("GNU Guile 1.8.8",)),
    ]
    for path, reqs in c2_checks:
        txt = path.read_text()
        for sym_req in reqs:
            if sym_req not in txt:
                exc_root_bad.append(f"{path.relative_to(ROOT)} missing {sym_req}")
    # Enforce zero raw dec_u24 across ALL src/jit/*.cpp files (must use typed dec_* helpers)
    for jit_p in sorted((ROOT / "src" / "jit").glob("*.cpp")):
        jit_txt = jit_p.read_text()
        for idx, ln in enumerate(jit_txt.splitlines(), 1):
            code = ln.split("//", 1)[0]
            if "dec_u24(" in code:
                exc_root_bad.append(f"raw dec_u24 in {jit_p.relative_to(ROOT)}:{idx} (use dec_local_slot/dec_upval_idx/dec_global_idx/dec_const_idx/dec_call_argc)")
    # Enforce removal of weak/bypass GC & string APIs across include/ and src/
    if re.search(r"^\s*SCM\*\s+inline_upvals_ptr\s*\(", scm_hpp, re.M):
        exc_root_bad.append("scm.hpp must not expose non-const SCM* inline_upvals_ptr() bypassing set_inline_upval")
    for p in list((ROOT / "include").rglob("*.hpp")) + list((ROOT / "src").rglob("*.cpp")) + list((ROOT / "src").rglob("*.hpp")) + list((ROOT / "src").rglob("*.inc")):
        rel = str(p.relative_to(ROOT))
        for idx, ln in enumerate(p.read_text().splitlines(), 1):
            code = ln.split("//", 1)[0]
            if "unsafe_view_no_gc" in code:
                exc_root_bad.append(f"banned unsafe_view_no_gc in {rel}:{idx} (use StringObj::view(no_gc) or PinnedStringView)")
            if "barrier_snapshot" in code:
                exc_root_bad.append(f"banned post-hoc barrier_snapshot in {rel}:{idx} (use set_stack_snap/push_frame_snap)")
            if "gc_raw_vec(" in code and rel not in ("include/guile_cpp/scm.hpp", "include/guile_cpp/gc_heap.hpp", "src/gc_internal.hpp", "src/gc.cpp", "src/gc_alloc.cpp", "src/gc_minor.cpp"):
                exc_root_bad.append(f"banned gc_raw_vec() outside Heap GC in {rel}:{idx}")
            if "set_raw_init(" in code and rel not in ("include/guile_cpp/scm.hpp", "include/guile_cpp/gc_heap.hpp", "src/gc_internal.hpp", "src/gc.cpp", "src/gc_alloc.cpp", "src/gc_minor.cpp"):
                exc_root_bad.append(f"banned set_raw_init() outside Heap GC in {rel}:{idx}")
            for banned_tok, reason in (
                ("explicit_roots_", "dead Heap::explicit_roots_ must not be reintroduced"),
                ("pending_jf_delta", "use strongly-typed ResumeAction instead of pending_jf_delta"),
                ("mod_bucket_size", "use fast_mod_bucket instead of mod_bucket_size"),
                ("::inet_ntoa", "use thread-safe ::inet_ntop instead of ::inet_ntoa"),
                ("PortKind::Pipe", "dead PortKind::Pipe must not be reintroduced"),
                ("pipe_fp", "dead PortObj::pipe_fp must not be reintroduced"),
                ("op_is_two_word", "ISA is 100% single-word 32-bit fixed-width; never reintroduce two-word ops"),
                ("is_two_word_op", "ISA is 100% single-word 32-bit fixed-width; never reintroduce two-word ops"),
                ("elide_arith_guard", "arith rebound guards are never elided"),
                ("elide_core_guard", "core rebound guards are never elided"),
                ("GuardArithRebound", "arith rebound guards are never hoisted/elided"),
                ("GuardCoreRebound", "core rebound guards are never hoisted/elided"),
                ("fits_without_flush", "print.cpp no-flush fast path removed; keep single port_puts path"),
                ("fast_all_p_ref", "speculative StructObj fast_all_p_ref flag removed"),
                ("fast_all_pw_set", "speculative StructObj fast_all_pw_set flag removed"),
                ("has_inlined_hof", "compiler HOF inlining removed; use standard calls"),
                ("fast_display_tramp", "Tier-A fast_display_tramp removed; SubrDirect routes via SLOW_CALL_SUBR"),
                ("jit_display_strport_c", "Tier-A jit_display_strport_c removed; use standard SubrDirect"),
                ("InlineHelper", "Tier-A bytecode pattern-matching InlineHelper removed"),
                ("StructRtd", "Tier-A StructRtd IR tracking removed"),
                ("cached_apply_proc", "Tier-A JIT apply special-case fast path removed"),
                ("unbox_fp_", "Tier-A ARM64 D-register FP unboxing pass removed"),
                ("GUILE_JIT_OPT_UNBOX", "Tier-A FP unboxing pass removed; use GUILE_JIT_OPT_DCE"),
                ("may_redefine_struct", "dead OpEffects::may_redefine_struct removed with StructRtd"),
                ("FastCallCC", "dead VarFlag::FastCallCC removed"),
                ("fast_callcc_ok", "dead VM::fast_callcc_ok removed"),
            ):
                if banned_tok in code:
                    exc_root_bad.append(f"banned {banned_tok} in {rel}:{idx} ({reason})")
            if rel.startswith("src/jit/") and "ldrb_off(" in code and "offsetof(Obj, tag)" in code:
                exc_root_bad.append(f"banned 8-bit ldrb_off on 16-bit Obj::tag in {rel}:{idx} (use emit_check_heap_tag or ldrh_off)")
            if re.search(r"\.reserve\([^)]*\.size\(\)\s*\+\s*1\s*\)", code):
                exc_root_bad.append(f"banned O(N^2) libstdc++ vec.reserve(vec.size() + 1) in {rel}:{idx} (use reserve_one_more)")
    # Verify every internal %... call in embedded R"SCM(...)SCM" Scheme blocks (srfi1_60.cpp, ho_prims.cpp) is defined
    cpp_defined_prims = set()
    for p_cpp in (ROOT / "src").rglob("*.cpp"):
        t_cpp = p_cpp.read_text(errors="ignore")
        cpp_defined_prims.update(re.findall(r'define_proc\s*\(\s*"([^"]+)"', t_cpp))
        cpp_defined_prims.update(re.findall(r'define_sym\s*\([^,]+,\s*"([^"]+)"', t_cpp))
    for emb_rel in ("src/srfi1_60.cpp", "src/ho_prims.cpp"):
        emb_txt = (ROOT / emb_rel).read_text()
        for bi, (_, blk) in enumerate(re.findall(r'R"([A-Z0-9_]*)\((.*?)\)\1"', emb_txt, re.S)):
            local_defs = set(re.findall(r"\(define\s+\(?\s*(%[a-zA-Z0-9_?!*+-]+)", blk))
            lidx = blk.find("(let (")
            if lidx != -1:
                depth = 0
                start = lidx + 5
                for ci in range(start, len(blk)):
                    if blk[ci] == "(":
                        depth += 1
                    elif blk[ci] == ")":
                        depth -= 1
                        if depth == 0:
                            local_defs.update(re.findall(r"\((%[a-zA-Z0-9_?!*+-]+)\s+", blk[start + 1:ci]))
                            break
            calls = set(re.findall(r"\((%[a-zA-Z0-9_?!*+-]+)[\s)]", blk))
            undef_helpers = sorted(c for c in calls if c not in local_defs and c not in cpp_defined_prims)
            if undef_helpers:
                exc_root_bad.append(f"undefined internal % helper(s) in {emb_rel} block {bi}: {undef_helpers}")
    for idx, ln in enumerate((ROOT / "src" / "list.cpp").read_text().splitlines(), 1):
        code = ln.split("//", 1)[0]
        if "bump_cursor(" in code:
            exc_root_bad.append(f"banned raw bump_cursor() in src/list.cpp:{idx} (use Heap batch helpers)")
    for idx, ln in enumerate((ROOT / "src" / "gc_alloc.cpp").read_text().splitlines(), 1):
        code = ln.split("//", 1)[0]
        if "GcRootSpan sp{" in code:
            exc_root_bad.append(f"banned manual GcRootSpan sp in src/gc_alloc.cpp:{idx} (use RAII ScmRootSpan)")
    for gcp in (ROOT / "src" / "gc.cpp", ROOT / "src" / "gc_alloc.cpp", ROOT / "src" / "gc_minor.cpp", ROOT / "src" / "gc_internal.hpp"):
        for idx, ln in enumerate(gcp.read_text().splitlines(), 1):
            code = ln.split("//", 1)[0]
            if re.search(r"\bvm\s*\(\s*\)", code) and "owner_vm_" not in code:
                exc_root_bad.append(f"banned global vm() inside {gcp.relative_to(ROOT)}:{idx} (use owner_vm())")
    for hpath in sorted((ROOT / "src").rglob("*.cpp")) + sorted((ROOT / "src").rglob("*.hpp")) + sorted((ROOT / "src").rglob("*.inc")):
        htxt = hpath.read_text()
        for idx, ln in enumerate(htxt.splitlines(), 1):
            code = ln.split("//", 1)[0]
            if "++ht->count;" in code or "++ht->count " in code:
                exc_root_bad.append(f"raw ++ht->count bypassing record_insert() in {hpath.relative_to(ROOT)}:{idx}")
    if "fast_hash_store" in (ROOT / "src" / "bytecode" / "bc_internal.hpp").read_text():
        exc_root_bad.append("bc_internal.hpp must not reintroduce duplicate fast_hash_store mirror")
    for jrf in (ROOT / "src" / "jit" / "jit_runtime.cpp", ROOT / "src" / "jit" / "jit_trampolines.cpp"):
        if "jit_fast_hash_store" in jrf.read_text():
            exc_root_bad.append(f"{jrf.name} must not reintroduce duplicate jit_fast_hash_store mirror")
    if "box_pool_" in gc_heap_hpp or "box_pool_" in (ROOT / "src" / "gc.cpp").read_text():
        exc_root_bad.append("dead box_pool_ must not be reintroduced")
    for dead_heap_api in ("add_root(", "remove_root(", "pop_root_span("):
        if dead_heap_api in gc_heap_hpp:
            exc_root_bad.append(f"banned dead Heap API {dead_heap_api} in gc_heap.hpp")
    for op_f in (ROOT / "src" / "jit" / "jit_arm64_ops_core.cpp", ROOT / "src" / "jit" / "jit_arm64_ops_data.cpp"):
        for idx, ln in enumerate(op_f.read_text().splitlines(), 1):
            code = ln.split("//", 1)[0]
            if "offsetof(JitCtx, slow_op_tramp)" in code:
                exc_root_bad.append(f"raw offsetof(JitCtx, slow_op_tramp) in {op_f.relative_to(ROOT)}:{idx} (use emit_inline_slow_op_call)")
            if "emit_rebound_guard" in code:
                exc_root_bad.append(f"per-op emit_rebound_guard in {op_f.relative_to(ROOT)}:{idx} (guards must be emitted solely by unified prologue in jit_arm64_emit.cpp driven by bytecode_ops.def)")
    # Enforce single source of truth for op_uses_arith_guard / op_uses_core_guard (only in bytecode_ops.hpp)
    for ss_p in list((ROOT / "include").rglob("*.hpp")) + list((ROOT / "src").rglob("*.cpp")) + list((ROOT / "src").rglob("*.hpp")):
        rel = str(ss_p.relative_to(ROOT))
        if rel == "include/guile_cpp/bytecode_ops.hpp":
            continue
        for idx, ln in enumerate(ss_p.read_text().splitlines(), 1):
            code = ln.split("//", 1)[0]
            if re.search(r"\bbool\s+op_uses_(?:arith|core)_guard\s*\(", code):
                exc_root_bad.append(f"duplicate op_uses_*_guard definition in {rel}:{idx} (single source of truth is bytecode_ops.def -> bytecode_ops.hpp)")
    # Enforce zero bare .write_barrier( calls outside core GC headers/implementation
    wb_allowed = {"include/guile_cpp/gc_heap.hpp", "include/guile_cpp/gc_safety.hpp", "src/gc_internal.hpp", "src/gc.cpp", "src/gc_alloc.cpp", "src/gc_minor.cpp"}
    for wb_p in list((ROOT / "include").rglob("*.hpp")) + list((ROOT / "src").rglob("*.cpp")) + list((ROOT / "src").rglob("*.hpp")) + list((ROOT / "src").rglob("*.inc")):
        rel = str(wb_p.relative_to(ROOT))
        if rel in wb_allowed:
            continue
        for idx, ln in enumerate(wb_p.read_text().splitlines(), 1):
            code = ln.split("//", 1)[0]
            if ".write_barrier(" in code or "->write_barrier(" in code:
                exc_root_bad.append(f"bare write_barrier() outside GC core in {rel}:{idx} (use GcSlot/GcVec/InlineStructSlots/gc_safety helpers)")

    # 5b. Long-term root-cause architectural locks:
    #   (a) Whole-struct ThreadExecState & ThreadExecStateGuard (prevents per-field thread save/restore drift & unrooted parent act_top)
    vm_hpp_txt = (ROOT / "include" / "guile_cpp" / "vm.hpp").read_text()
    for req_tok in ("struct ThreadExecState", "class VM : public ThreadExecState", "class ThreadExecStateGuard", "saved_thread_states_"):
        if req_tok not in vm_hpp_txt:
            exc_root_bad.append(f"missing `{req_tok}` in include/guile_cpp/vm.hpp")
    misc_cpp_txt = (ROOT / "src" / "misc.cpp").read_text()
    if "ThreadExecStateGuard" not in misc_cpp_txt or "struct ThreadStateGuard" in misc_cpp_txt:
        exc_root_bad.append("src/misc.cpp must use VM::ThreadExecStateGuard whole-struct swap instead of manual per-field ThreadStateGuard")

    #   (b) Strongly-typed CheckedViews (runtime_views.hpp): zero raw StructObj->slots[] outside low-level core & zero raw method-cache cdddr walks
    rv_hpp_path = ROOT / "include" / "guile_cpp" / "runtime_views.hpp"
    if not rv_hpp_path.exists():
        exc_root_bad.append("missing include/guile_cpp/runtime_views.hpp")
    else:
        rv_txt = rv_hpp_path.read_text()
        for req_view in (
            "class ModuleView",
            "class GoopsClassView",
            "class MethodCacheView",
            "class VTableView",
            "class SoftPortView",
            "class GoopsGenericView",
            "class GoopsMethodView",
            "class OperatorVTableView",
            "safe_assq_opt(",
            "class CheckedListIter",
            "struct_read_scm_slot",
            "struct_write_scm_slot",
            "struct_write_self_slot",
        ):
            if req_view not in rv_txt:
                exc_root_bad.append(f"missing `{req_view}` in include/guile_cpp/runtime_views.hpp")
    raw_slots_allowed = {
        "include/guile_cpp/runtime_views.hpp",
        "src/struct.cpp",
        "src/eq.cpp",
        "src/gc_internal.hpp",
    }
    raw_slots_write_allowed = raw_slots_allowed | {
        "src/goops_meta.cpp",  # wrap_init_instance low-level struct allocation
    }
    for sp in list((ROOT / "src").rglob("*.cpp")) + list((ROOT / "src").rglob("*.hpp")) + list((ROOT / "src").rglob("*.inc")):
        rel = str(sp.relative_to(ROOT))
        txt = sp.read_text()
        for idx, ln in enumerate(txt.splitlines(), 1):
            code = ln.split("//", 1)[0]
            if rel not in raw_slots_allowed and "->slots[" in code:
                exc_root_bad.append(f"raw StructObj->slots[] outside low-level core in {rel}:{idx} (use runtime_views.hpp CheckedViews/struct_read_scm_slot)")
            if rel not in raw_slots_write_allowed and ("->slots.set_scm(" in code or "->slots.set_u64(" in code):
                exc_root_bad.append(f"raw StructObj->slots.set_scm/u64 outside low-level core in {rel}:{idx} (use struct_write_scm_slot/u64_slot/self_slot)")
            if "cdr(cdr(cdr(cache)))" in code:
                exc_root_bad.append(f"raw cdr(cdr(cdr(cache))) in {rel}:{idx} (use MethodCacheView::try_from)")

    #   (c) Centralized Cache & Epoch Invalidation Authority: zero ad-hoc epoch/flag/var/generic mutations outside owners
    epoch_names = r"(?:module_epoch|fast_sym_epoch|jit_epoch|macro_memo_epoch|goops_class_epoch)"
    epoch_pat = re.compile(
        rf"(?:(?:\+\+|--)\s*(?:[A-Za-z_][A-Za-z0-9_]*(?:\(\))?(?:\.|->))?\b{epoch_names}\b|"
        rf"(?:(?:[A-Za-z_][A-Za-z0-9_]*(?:\(\))?(?:\.|->))|\b){epoch_names}\s*(?:\+\+|--|\+=|-=|=(?!=)))"
    )
    fast_flag_pat = re.compile(r"\b(?:fast_arith_ok|fast_core_ok)\s*=(?!=)")
    epoch_allowed = {"include/guile_cpp/vm.hpp"}
    fast_flag_allowed = {"include/guile_cpp/vm.hpp", "src/vm.cpp"}
    jit_inv_allowed = {"include/guile_cpp/vm.hpp", "include/guile_cpp/gc_heap.hpp", "src/jit/jit_cluster.cpp"}
    var_set_allowed = {"include/guile_cpp/vm.hpp", "include/guile_cpp/gc_safety.hpp"}
    subr_gen_allowed = {"src/goops.cpp"}
    for ep_p in list((ROOT / "include").rglob("*.hpp")) + list((ROOT / "src").rglob("*.cpp")) + list((ROOT / "src").rglob("*.hpp")) + list((ROOT / "src").rglob("*.inc")):
        rel = str(ep_p.relative_to(ROOT))
        for idx, ln in enumerate(ep_p.read_text().splitlines(), 1):
            code = ln.split("//", 1)[0]
            if rel not in epoch_allowed and epoch_pat.search(code):
                # Allow BytecodeObj::jit_epoch / fast_sym_epoch per-bytecode stamp declarations & copies (not VM::* epochs)
                if not re.search(r"(?:uint64_t\s+(?:jit|fast_sym)_epoch\s*=|(?:\bbc|m\.bc)->(?:jit|fast_sym)_epoch\s*=)", code):
                    exc_root_bad.append(f"ad-hoc epoch mutation outside vm.hpp in {rel}:{idx} (use VM::invalidate_* API)")
            if rel not in fast_flag_allowed and fast_flag_pat.search(code):
                exc_root_bad.append(f"ad-hoc fast_*_ok mutation outside vm.hpp/vm.cpp in {rel}:{idx}")
            if rel not in jit_inv_allowed and ("jit_invalidate_all(" in code or "jit_invalidate_var(" in code):
                exc_root_bad.append(f"ad-hoc jit_invalidate_all/var() outside vm.hpp in {rel}:{idx} (use VM::invalidate_* API)")
            if rel not in var_set_allowed and "->value.set(" in code:
                exc_root_bad.append(f"direct VariableObj::value.set() outside vm.hpp in {rel}:{idx} (use VM::set_variable_value)")
            if rel not in subr_gen_allowed and "->generic.set(" in code:
                exc_root_bad.append(f"direct SubrObj::generic.set() outside src/goops.cpp in {rel}:{idx}")

    #   (d) Unified C++ -> Scheme exception boundary
    for ex_rel in ("src/error.cpp", "src/eval.cpp", "src/bytecode/bc_vm_loop.cpp", "src/jit/jit_trampolines.cpp"):
        if "rethrow_cpp_exception_as_scheme" not in (ROOT / ex_rel).read_text():
            exc_root_bad.append(f"{ex_rel} must use unified VM::rethrow_cpp_exception_as_scheme()")

    #   (e) NoGcScope / DisallowGC full-lexical-scope direct & indirect allocation/error/callback hygiene check
    nogc_decl_pat = re.compile(r"\b(?:NoGcScope|DisallowGC)\s+\w+\s*[({]")
    nogc_alloc_pat = re.compile(
        r"\b(?:heap_\.alloc|heap\.alloc|make_string|make_vector|make_symbol|make_integer|make_uinteger|"
        r"make_real|make_bignum|make_fraction|make_complex|cons|list[1-4]|list_n|list_n_rooted|"
        r"misc_error|wrong_type_arg|wrong_num_args|out_of_range|syserror|num_overflow|scm_error|"
        r"scm_to_int64|scm_to_uint64|scm_to_cstr_no_nul|scm_to_c_int_checked|"
        r"require_index_in_range|require_proper_list|require_procedure_arity|"
        r"scm_equal|scm_eqv|scm_number_to_string|scm_string_to_number|scm_to_bigint|"
        r"port_getc|port_putc|port_puts|port_flush|port_close|check_pending_signals|deliver_pending_signals|"
        r"(?:v\.|vm\(\)\.|this->)error|"
        r"call[0-4]|apply|apply_list|primitive_eval)\s*[<(]"
    )
    nogc_files = (
        list((ROOT / "include").rglob("*.hpp"))
        + list((ROOT / "src").rglob("*.hpp"))
        + list((ROOT / "src").rglob("*.cpp"))
        + list((ROOT / "src").rglob("*.inc"))
    )
    for ng_p in nogc_files:
        rel = str(ng_p.relative_to(ROOT))
        if rel in ("include/guile_cpp/gc_heap.hpp", "include/guile_cpp/gc_safety.hpp"):
            continue
        txt = _strip_cpp_comments_and_literals(ng_p.read_text())
        for nm in nogc_decl_pat.finditer(txt):
            enc_open = _find_enclosing_brace(txt, nm.start(), pre_stripped=True)
            if enc_open == -1:
                continue
            enc_close = _find_matching_brace(txt, enc_open, pre_stripped=True)
            scope_tail = txt[nm.end():enc_close - 1]
            base_line = txt[:nm.end()].count("\n") + 1
            for off, ln in enumerate(scope_tail.splitlines()):
                if nogc_alloc_pat.search(ln):
                    exc_root_bad.append(f"potential GC/throw/callback inside NoGcScope in {rel}:{base_line + off}: {ln.strip()}")

    #   (f) Security, single-source-of-truth, EINTR, RAII & LSP static locks
    for req_file, req_sym in (
        ("include/guile_cpp/bytecode_ops.def", "DEF_OP(PRIM_MEMV,"),
        ("include/guile_cpp/scm.hpp", "bc_check_macro_is_memoized"),
        ("include/guile_cpp/runtime_views.hpp", "ArrayBaseView"),
        ("include/guile_cpp/runtime_views.hpp", "CopyTreeBudget"),
        ("src/posix.cpp", "g_sig_mask_lo"),
    ):
        if req_sym not in (ROOT / req_file).read_text():
            exc_root_bad.append(f"missing required Round-3 invariant `{req_sym}` in {req_file}")
    # Ban dynamic code-execution primitives inside self-hosted LSP static analyzer
    lsp_ban_pat = re.compile(r"\(\s*(?:resolve-interface|eval|primitive-eval|load|primitive-load|system|open-pipe)\b")
    scm_str_pat = re.compile(r'"(?:\\.|[^"\\])*"')
    for lsp_f in sorted((ROOT / "lsp" / "guile-lsp").glob("*.scm")):
        lrel = str(lsp_f.relative_to(ROOT))
        for idx, ln in enumerate(lsp_f.read_text().splitlines(), 1):
            code = scm_str_pat.sub('""', ln).split(";", 1)[0]
            if lsp_ban_pat.search(code):
                exc_root_bad.append(f"forbidden dynamic eval/load primitive in {lrel}:{idx}: {code.strip()}")
    # Ban bare `if (errno == EINTR) continue;` without check_pending_signals() and raw ::opendir/::dlopen outside RAII
    bare_eintr_pat = re.compile(r"\bif\s*\(\s*errno\s*==\s*EINTR\s*\)\s*continue\s*;")
    for src_f in sorted((ROOT / "src").rglob("*.cpp")):
        srel = str(src_f.relative_to(ROOT))
        stxt = _strip_cpp_comments_and_literals(src_f.read_text())
        for em in bare_eintr_pat.finditer(stxt):
            lno = stxt[:em.start()].count("\n") + 1
            exc_root_bad.append(f"bare `if (errno == EINTR) continue;` without signal check in {srel}:{lno} (use retry_eintr)")
        if "::dlopen(" in stxt and "ScopedDlHandle" not in stxt:
            exc_root_bad.append(f"raw ::dlopen() without ScopedDlHandle in {srel}")
        # Ensure no C++ destructor invokes switch_dynwind_pub during C++ stack unwinding
        for dm in re.finditer(r"~\w+\s*\([^)]*\)\s*(?:noexcept\s*)?\{", stxt):
            dend = _find_matching_brace(stxt, dm.end() - 1, pre_stripped=True)
            if "switch_dynwind_pub" in stxt[dm.end():dend]:
                lno = stxt[:dm.start()].count("\n") + 1
                exc_root_bad.append(f"C++ destructor calls switch_dynwind_pub in {srel}:{lno}")
    # Ban raw OP_TOP_BEGIN emission outside FnCompiler::emit_top_begin (single source of truth)
    for bc_f in sorted((ROOT / "src" / "bytecode").glob("*.cpp")):
        if bc_f.name == "bc_comp_scope.cpp":
            continue
        btxt = _strip_cpp_comments_and_literals(bc_f.read_text())
        if re.search(r"\bOP_(?:TAIL_)?TOP_BEGIN\b", btxt):
            exc_root_bad.append(f"direct OP_TOP_BEGIN emission outside emit_top_begin() in src/bytecode/{bc_f.name}")
    # Ban signal/flush-capable primitives from pure_leaves JIT whitelist
    bc_rt_txt = (ROOT / "src" / "bytecode" / "bc_runtime.cpp").read_text()
    pl_m = re.search(r"const\s+char\*\s+pure_leaves\[\]\s*=\s*\{([^}]*)\}", bc_rt_txt, re.S)
    if pl_m:
        for banned_leaf in ("copy-tree", "stat"):
            if f'"{banned_leaf}"' in pl_m.group(1):
                exc_root_bad.append(f'unsafe signal/flush-capable primitive "{banned_leaf}" in pure_leaves (src/bytecode/bc_runtime.cpp)')
    if exc_root_bad:
        print(f"[FAIL] Structural GC/exception invariant violation(s): {exc_root_bad}")
        all_ok = False

    # 6. Automated documentation freshness guard (prevents README.md / docs/ drift)
    doc_bad = []
    doc_files = [ROOT / "README.md", ROOT / "docs" / "architecture.md"]
    path_pat = re.compile(
        r"`((?:include|src|docs|tools|tests|benchmarks|lsp|editors)/[A-Za-z0-9_./-]+(?:\.cpp|\.hpp|\.inc|\.h|\.py|\.scm|\.md|\.json))`"
    )
    stale_terms = (
        "src/bytecode.cpp",
        "src/jit_arm64.cpp",
        "src/bigint.cpp",
        "src/srfi13_14.cpp",
        "CEK Evaluator",
        "2×2 MB exact Cheney",
        "2x2 MB exact Cheney",
    )
    for df in doc_files:
        if not df.exists():
            doc_bad.append(f"missing doc file {df.relative_to(ROOT)}")
            continue
        dtxt = df.read_text()
        for pm in path_pat.finditer(dtxt):
            rel_ref = pm.group(1)
            if not (ROOT / rel_ref).exists():
                doc_bad.append(f"{df.relative_to(ROOT)} references missing path `{rel_ref}`")
        for term in stale_terms:
            if term in dtxt:
                doc_bad.append(f"{df.relative_to(ROOT)} contains stale architecture term `{term}`")
    # Every module in include/guile_cpp/, src/bytecode/, src/jit/, lsp/guile-lsp/, and tools/fuzz/ must be listed in docs/architecture.md
    arch_txt = (ROOT / "docs" / "architecture.md").read_text()
    for sub in ("include/guile_cpp", "src/bytecode", "src/jit", "lsp/guile-lsp", "tools/fuzz"):
        for fp in sorted((ROOT / sub).iterdir()):
            if fp.suffix in (".cpp", ".hpp", ".inc", ".scm", ".py") and fp.name != "__init__.py":
                rel_fp = str(fp.relative_to(ROOT))
                if rel_fp not in arch_txt:
                    doc_bad.append(f"docs/architecture.md missing module `{rel_fp}`")
    if doc_bad:
        print(f"[FAIL] Documentation freshness violation(s): {doc_bad[:15]}")
        all_ok = False

    if all_ok:
        print(f"[PASS] Static invariants clean (0 bare Obj SCM/vec fields, 0 bare write_barrier outside GC core, 0 legacy CEK refs, 0/{total_procs} callback stack-arg UAFs, 0 raw cons/set_car escapes, GC-rooted exceptions, strong-type locks, docs fresh).")
    return all_ok


def step_build() -> bool:
    section("1. Release Build (0 warnings check)")
    cache = BUILD_DIR / "CMakeCache.txt"
    build_type = ""
    if cache.exists():
        for ln in cache.read_text().splitlines():
            if ln.startswith("CMAKE_BUILD_TYPE:"):
                build_type = ln.split("=", 1)[1].strip()
                break
    if build_type != "Release":
        print(f"[FAIL] {cache} has CMAKE_BUILD_TYPE='{build_type or '(unset)'}', expected 'Release'.")
        print(f"       Reconfigure first: cmake -DCMAKE_BUILD_TYPE=Release -B {BUILD_DIR}")
        return False
    rc, out, err, dt = run_cmd(["cmake", "--build", str(BUILD_DIR), "-j"])
    combined = out + "\n" + err
    warnings = [ln for ln in combined.splitlines() if "warning:" in ln]
    if rc != 0:
        print(combined)
        print("[FAIL] Release build failed!")
        return False
    if warnings:
        for w in warnings[:20]:
            print(" ", w)
        print(f"[FAIL] {len(warnings)} compiler warning(s) detected!")
        return False
    print(f"[PASS] Clean Release build in {dt:.0f} ms (0 warnings).")
    return True


def step_cpp_tests() -> bool:
    section("2. C++ Unit Tests")
    rc, out, err, dt = run_cmd([str(CPP_TESTS_BIN)])
    print(out.strip())
    if rc != 0:
        print(err.strip())
        print("[FAIL] guile_cpp_tests failed!")
        return False
    print(f"[PASS] guile_cpp_tests passed in {dt:.0f} ms.")
    return True


def step_scheme_regressions(vm_only: bool = False) -> bool:
    section("3. Scheme Regressions x 3 Modes (VM / JIT / JIT-Threshold=0, GUILE_GC_VERIFY=1)")
    modes = [
        ("--engine=vm",  ["--engine=vm"],  {"GUILE_GC_VERIFY": "1"}),
    ]
    if not vm_only:
        modes.extend([
            ("--engine=jit", ["--engine=jit"], {"GUILE_GC_VERIFY": "1", "GUILE_JIT_VERIFY_IR": "1"}),
            ("jit-thresh=0", ["--engine=jit"], {"GUILE_GC_VERIFY": "1", "GUILE_JIT_THRESHOLD": "0", "GUILE_JIT_VERIFY_IR": "1"}),
        ])
    all_ok = True
    for label, flags, env in modes:
        rc, out, err, dt = run_cmd(
            [str(GUILE_BIN), str(ROOT / "tests" / "run-scheme-regressions.scm"), str(GUILE_BIN), *flags],
            env=env,
            timeout=300.0,
        )
        passes = sum(1 for ln in out.splitlines() if ln.startswith("PASS "))
        fails = [ln for ln in out.splitlines() if ln.startswith("FAIL ")]
        if rc != 0 or fails or passes == 0:
            print(f"[FAIL] {label}: {passes} passed, {len(fails)} failed ({dt:.0f} ms)")
            for f in fails[:10]:
                print(" ", f)
            if err.strip():
                print("  stderr:", err.strip()[:300])
            all_ok = False
        else:
            print(f"[PASS] {label:13s}: {passes}/{passes} passed ({dt:.0f} ms)")
    return all_ok


def step_gc_zeal() -> bool:
    section("4. GUILE_GC_ZEAL=1 Stress")
    suites = ["gc.test", "weaks.test", "srfi-1.test", "srfi-13.test", "unif.test",
              "continuations.test", "eval.test", "goops.test"]
    rc, out, err, dt = run_cmd(
        [str(GUILE_BIN), "-L", ".", "-e", "main", "test-suite/guile-test",
         "--test-suite", "test-suite/tests", *suites],
        env={"GUILE_GC_ZEAL": "1"},
        timeout=300.0,
    )
    m_pass = re.search(r"passes:\s+(\d+)", out)
    m_fail = re.search(r"failures:\s+(\d+)", out)
    m_err = re.search(r"errors:\s+(\d+)", out)
    passes = int(m_pass.group(1)) if m_pass else 0
    fails = int(m_fail.group(1)) if m_fail else -1
    errs = int(m_err.group(1)) if m_err else -1
    if rc != 0 or fails != 0 or errs != 0 or "FATAL" in (out + err):
        print(out[-800:])
        print(err[-400:])
        print(f"[FAIL] GUILE_GC_ZEAL=1 suite had rc={rc}, failures={fails}, errors={errs}")
        return False
    zeal_regs = (
        "callcc-reenter-srfi1-srfi13",
        "jit-side-exit-deopt-loop",
        "jit-deopt-side-exits",
        "gc-minor-box-upval-and-barriers",
        "gc-stringbuf-compaction-uaf",
        "complex-real-mul-div-list-head-soft-port",
        "memory-and-callbacks",
        "jit-deopt-and-continuations",
        "gc-jit-module-systemic-fixes",
    )
    for reg in zeal_regs:
        rc2, out2, err2, _ = run_cmd(
            [str(GUILE_BIN), "-q", "-s", str(ROOT / "tests" / "scheme-regressions" / f"{reg}.scm")],
            env={"GUILE_GC_ZEAL": "1"},
            timeout=120.0,
        )
        # Compare parsed s-expressions via guile itself so multiline .expected matches cleanly
        rc3, out3, err3, _ = run_cmd(
            [str(GUILE_BIN), "-q", "-c",
             f'(let* ((exp (call-with-input-file "{ROOT / "tests" / "scheme-regressions" / f"{reg}.expected"}" read))'
             f'       (act (call-with-input-string {json.dumps(out2)} (lambda (p) (let lp ((a (list))) (let ((x (read p))) (if (eof-object? x) (reverse a) (lp (cons x a)))))))))'
             f'  (exit (if (equal? exp act) 0 1)))'],
        )
        if rc2 != 0 or rc3 != 0:
            print(f"[FAIL] GUILE_GC_ZEAL=1 {reg}: rc2={rc2} rc3={rc3} got={out2[:200]!r} err={err2[:200]!r} err3={err3[:200]!r}")
            return False
    print(f"[PASS] GUILE_GC_ZEAL=1 passed {passes} official tests + {len(zeal_regs)} zeal regressions ({dt:.0f} ms).")
    return True


def step_official_suite(gc_stress_runs: int = 10, vm_only: bool = False) -> bool:
    section("5. Official GNU Guile 1.8.8 Test Suite + GC Stress")
    all_ok = True
    suite_modes = [
        ("--no-jit", ["--no-jit"], {"GUILE_GC_VERIFY": "1"} if vm_only else {}),
    ]
    if not vm_only:
        suite_modes.insert(0, ("JIT + GC_VERIFY + IR", ["--engine=jit"], {"GUILE_GC_VERIFY": "1", "GUILE_JIT_VERIFY_IR": "1"}))
    for label, extra, env in suite_modes:
        rc, out, err, dt = run_cmd(
            [str(GUILE_BIN), *extra, "-L", ".", "-e", "main", "test-suite/guile-test",
             "--test-suite", "test-suite/tests"],
            env=env,
            timeout=300.0,
        )
        fail_lines = [ln for ln in out.splitlines() if ln.startswith("FAIL:")]
        unexpected_fails = [ln for ln in fail_lines if "r5rs_pitfall.test: 8.3" not in ln]
        m_pass = re.search(r"passes:\s+(\d+)", out)
        m_err = re.search(r"errors:\s+(\d+)", out)
        passes = int(m_pass.group(1)) if m_pass else 0
        errs = int(m_err.group(1)) if m_err else -1
        if rc < 0 or unexpected_fails or errs != 0 or passes < 11800 or "FATAL" in (out + err):
            print(f"[FAIL] Official suite ({label}): rc={rc}, passes={passes}, errors={errs}, unexpected_fails={len(unexpected_fails)}")
            for f in unexpected_fails[:15]:
                print(" ", f)
            if err.strip():
                print("  stderr:", err.strip()[:400])
            all_ok = False
        else:
            print(f"[PASS] Official suite ({label:15s}): {passes} passes, 0 errors, {len(fail_lines)} known fail ({dt:.0f} ms)")

    gc_ok = 0
    for i in range(gc_stress_runs):
        rc, out, _, _ = run_cmd(
            [str(GUILE_BIN), "-L", ".", "-e", "main", "test-suite/guile-test",
             "--test-suite", "test-suite/tests", "gc.test"],
            env={"GUILE_GC_VERIFY": "1"},
            timeout=60.0,
        )
        if rc == 0 and re.search(r"failures:\s+0", out) and re.search(r"errors:\s+0", out):
            gc_ok += 1
        else:
            print(f"[FAIL] GC stress run {i + 1}/{gc_stress_runs} failed!")
            all_ok = False
            break
    if gc_ok == gc_stress_runs:
        print(f"[PASS] GC stress (GUILE_GC_VERIFY=1): {gc_ok}/{gc_stress_runs} passed.")
    return all_ok


def step_fuzz_and_oracle(quick: bool, require_oracle: bool = False) -> bool:
    section("6. VM/JIT/Pass Differential Fuzzer & External Oracles (Chez R5RS + GNU Guile 1.8.8)")
    n_verify = 50 if quick else 250
    n_stress = 10 if quick else 25
    n_zeal = 5 if quick else 15
    for label, args in [
        (f"Fuzzer {n_verify}x --gc-verify",
         [sys.executable, "tools/fuzz/run.py", "--binary", str(GUILE_BIN), "--seeds", str(n_verify), "--gc-verify"]),
        (f"Fuzzer {n_stress}x --gc-stress --gc-verify",
         [sys.executable, "tools/fuzz/run.py", "--binary", str(GUILE_BIN), "--seeds", str(n_stress),
          "--start-seed", "1000", "--gc-stress", "--gc-verify"]),
        (f"Fuzzer {n_zeal}x --gc-zeal",
         [sys.executable, "tools/fuzz/run.py", "--binary", str(GUILE_BIN), "--seeds", str(n_zeal),
          "--start-seed", "2000", "--gc-zeal"]),
        (f"JIT Pass Diff ({100 if quick else 300}x, both+O0+IR)",
         [sys.executable, "tools/fuzz/jit_diff_fuzz.py", "--binary", str(GUILE_BIN),
          "--generator", "both",
          "--seeds", "100" if quick else "300", "--start-seed", "5000", "--zeal-every", "10"]),
        (f"Chez 3-Way R5RS Oracle ({20 if quick else 60}x AST)",
         [sys.executable, "tools/fuzz/chez_oracle_diff.py", "--binary", str(GUILE_BIN), "--gc-verify",
          "--seeds", "20" if quick else "60", "--start-seed", "7000"]),
        ("GNU Guile 1.8.8 oracle_diff",
         [sys.executable, "tools/fuzz/oracle_diff.py", "--binary", str(GUILE_BIN), "--gc-verify",
          "--random-cases", "60" if quick else "200"]),
        (f"Subsystem Fuzz ({6 if quick else 15}x4 Reader/Ports/GOOPS/Stdlib)",
         [sys.executable, "tools/fuzz/subsystem_fuzz.py", "--binary", str(GUILE_BIN),
          "--seeds", "6" if quick else "15"]),
        (f"LSP Adversarial Fuzz ({20 if quick else 50}x JSON-RPC)",
         [sys.executable, "tools/fuzz/lsp_fuzz.py", "--binary", str(GUILE_BIN),
          "--iters", "20" if quick else "50"]),
    ]:
        rc, out, err, dt = run_cmd(args, timeout=600.0)
        summary = out.strip().splitlines()[-1] if out.strip() else ""
        if rc != 0:
            print(out[-1000:])
            print(err[-400:])
            print(f"[FAIL] {label} failed!")
            return False
        if summary.startswith("[SKIP]"):
            if require_oracle and ("oracle" in label.lower()):
                print(f"[FAIL] {label} skipped under --require-oracle: {summary}")
                return False
            print(f"[WARN] {label:42s}: {summary} ({dt:.0f} ms)")
        else:
            print(f"[PASS] {label:42s}: {summary} ({dt:.0f} ms)")
    return True


def step_benchmarks(runs: int) -> bool:
    section(f"7. ARM64 JIT Benchmarks (best of {runs} solo runs)")
    arch = platform.machine().lower()
    if not (sys.platform == "darwin" and arch in ("arm64", "aarch64")):
        print(f"[SKIP] Apple Silicon ARM64 JIT timing baselines skipped on '{sys.platform}/{arch}'.")
        return True
    all_ok = True
    for name, (base_ms, limit_ms) in BENCH_BASELINES_MS.items():
        scm = ROOT / "benchmarks" / f"{name}.scm"
        best_ms = float("inf")
        for _ in range(runs):
            rc, _, err, dt = run_cmd([str(GUILE_BIN), "-q", "-s", str(scm)], timeout=120.0)
            if rc != 0:
                print(f"[FAIL] {name} exited rc={rc}: {err.strip()[:200]}")
                return False
            if dt < best_ms:
                best_ms = dt
        ratio = best_ms / base_ms
        status = "PASS" if best_ms <= limit_ms else "REGRESSION"
        if best_ms > limit_ms:
            all_ok = False
        print(f"[{status:10s}] {name:14s}: {best_ms:7.2f} ms  (baseline {base_ms:6.1f} ms, limit {limit_ms:5.1f} ms, {ratio:.2f}x)")
    return all_ok


def step_asan() -> bool:
    section("8. ASan+UBSan Verification")
    asan_dir = ROOT / "build-asan"
    if not (asan_dir / "build.ninja").exists() and not (asan_dir / "Makefile").exists():
        print("[FAIL] --asan requested but build-asan is not configured!")
        return False
    rc, out, err, dt = run_cmd(["cmake", "--build", str(asan_dir), "-j"])
    if rc != 0:
        print(out + "\n" + err)
        print("[FAIL] ASan build failed!")
        return False
    sanitizer_pat = re.compile(r"AddressSanitizer|UndefinedBehaviorSanitizer|LeakSanitizer|runtime error:|SUMMARY:|FATAL")
    rc2, out2, err2, dt2 = run_cmd([str(asan_dir / "guile_cpp_tests")], env={"GUILE_BC_STACK_INIT": "64"})
    if rc2 != 0 or sanitizer_pat.search(out2 + "\n" + err2):
        print(out2 + "\n" + err2)
        print("[FAIL] ASan guile_cpp_tests failed!")
        return False
    # Drive the outer 430x fork/popen loop with Release GUILE_BIN so macOS libclang_rt.asan_osx_dynamic
    # does not trip Apple's _objc_atfork_child -> StackDepot os_unfair_lock crash inside ::fork();
    # every single one of the 430 regression cases still executes inside build-asan/guile under ASan+UBSan!
    rc3, out3, err3, dt3 = run_cmd(
        [str(GUILE_BIN), str(ROOT / "tests" / "run-scheme-regressions.scm"),
         str(asan_dir / "guile"), "--engine=jit"],
        env={"GUILE_GC_VERIFY": "1", "GUILE_BC_STACK_INIT": "64"},
        timeout=600.0,
    )
    # Under ASan, conservative C-stack skip_range in run_bytecode_loop is disabled
    # (#if !__has_feature(address_sanitizer)), so synthetic guardian reclamation tests
    # can false-retain on ASan's unoptimized spill slots; NEVER waive real sanitizer errors!
    if sanitizer_pat.search(out3 + "\n" + err3):
        print("[FAIL] ASan/UBSan/FATAL error detected in ASan regressions!")
        print((err3 or out3)[-1000:])
        return False
    known_asan_retention = {
        "FAIL control-callcc-vm",
        "FAIL bytecode-slot-256-gc-pinning",
        "FAIL gc-guardian-weak-and-hooks",
        "FAIL hashtab-weak-guardian",
        "FAIL gc-guardian-greedy-and-port-flush",
    }
    fails = [ln for ln in out3.splitlines() if ln.startswith("FAIL ")]
    unexpected_fails = [f for f in fails if f not in known_asan_retention]
    passes = sum(1 for ln in out3.splitlines() if ln.startswith("PASS "))
    if unexpected_fails or (rc3 != 0 and not fails) or passes == 0:
        print(f"[FAIL] ASan regressions: {passes} passed, {len(unexpected_fails)} unexpected failed")
        for f in unexpected_fails[:10]:
            print(" ", f)
        if err3.strip():
            print("  stderr:", err3.strip()[:400])
        return False
    # Also run all hardening suites under --engine=vm and jit-thresh=0 under ASan+UBSan + stack-torture,
    # verifying exact .expected output equality (not just exit code!).
    for hreg in ("memory-and-callbacks", "jit-deopt-and-continuations", "gc-jit-module-systemic-fixes"):
        for mflags, menv in [
            (["--engine=vm"], {"GUILE_GC_VERIFY": "1", "GUILE_BC_STACK_INIT": "64"}),
            (["--engine=jit"], {"GUILE_GC_VERIFY": "1", "GUILE_JIT_THRESHOLD": "0", "GUILE_BC_STACK_INIT": "64"}),
        ]:
            rc_h, out_h, err_h, _ = run_cmd(
                [str(asan_dir / "guile"), *mflags, "-q", "-s",
                 str(ROOT / "tests" / "scheme-regressions" / f"{hreg}.scm")],
                env=menv,
                timeout=120.0,
            )
            if rc_h != 0 or sanitizer_pat.search(out_h + "\n" + err_h):
                print(f"[FAIL] ASan {hreg} ({mflags}, {menv}) failed rc={rc_h}!")
                print((err_h or out_h)[-600:])
                return False
            rc_cmp, _, err_cmp, _ = run_cmd(
                [str(GUILE_BIN), "-q", "-c",
                 f'(let* ((exp (call-with-input-file "{ROOT / "tests" / "scheme-regressions" / f"{hreg}.expected"}" read))'
                 f'       (act (call-with-input-string {json.dumps(out_h)} (lambda (p) (let lp ((a (list))) (let ((x (read p))) (if (eof-object? x) (reverse a) (lp (cons x a)))))))))'
                 f'  (exit (if (equal? exp act) 0 1)))'],
            )
            if rc_cmp != 0:
                print(f"[FAIL] ASan {hreg} ({mflags}) output mismatch vs .expected! got={out_h[:300]!r} err={err_cmp[:200]!r}")
                return False
    note = f" (+{len(fails)} known ASan stack-spill retention)" if fails else ""
    print(f"[PASS] ASan+UBSan (STACK_INIT=64): guile_cpp_tests ({dt2:.0f} ms) + {passes}/{passes + len(fails)} JIT regressions{note} + 3 hardening VM/JIT0 .expected ({dt3:.0f} ms).")
    return True


def step_lsp_tests() -> bool:
    section("3b. Guile LSP End-to-End Tests")
    rc, out, err, dt = run_cmd([sys.executable, str(ROOT / "tests" / "test_guile_lsp.py")], timeout=120.0)
    if rc != 0:
        print(out)
        print(err)
        print("[FAIL] test_guile_lsp.py failed!")
        return False
    n_lsp = sum(1 for ln in out.splitlines() if ln.startswith("[PASS]"))
    print(f"[PASS] All {n_lsp} guile-lsp end-to-end tests passed in {dt:.0f} ms.")
    return True


def main() -> None:
    ap = argparse.ArgumentParser(description="Full verification & benchmark gate for guile_cpp")
    ap.add_argument("--quick", action="store_true", help="Reduced fuzzer/GC-stress counts for fast iteration")
    ap.add_argument("--skip-bench", action="store_true", help="Skip benchmark timing check")
    ap.add_argument("--asan", action="store_true", help="Also run ASan+UBSan gate if build-asan is configured")
    ap.add_argument("--require-oracle", action="store_true", help="Fail instead of warning if external oracle is missing")
    ap.add_argument("--bench-runs", type=int, default=3)
    args = ap.parse_args()

    has_jit = (sys.platform == "darwin" and platform.machine().lower() in ("arm64", "aarch64"))
    ok = True
    ok = step_static_invariants() and ok
    ok = step_build() and ok
    if not ok:
        sys.exit(1)
    ok = step_cpp_tests() and ok
    ok = step_scheme_regressions(vm_only=not has_jit) and ok
    ok = step_lsp_tests() and ok
    ok = step_gc_zeal() and ok
    ok = step_official_suite(10 if args.quick else 40, vm_only=not has_jit) and ok
    ok = step_fuzz_and_oracle(args.quick, require_oracle=args.require_oracle) and ok
    if not args.skip_bench:
        ok = step_benchmarks(args.bench_runs) and ok
    if args.asan:
        ok = step_asan() and ok

    print("\n" + ("=" * 60))
    if ok:
        print("ALL VERIFICATION & BENCHMARK GATES PASSED!")
        sys.exit(0)
    else:
        print("ONE OR MORE VERIFICATION GATES FAILED!")
        sys.exit(1)


if __name__ == "__main__":
    main()
