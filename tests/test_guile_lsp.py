#!/usr/bin/env python3
"""End-to-end JSON-RPC 2.0 test suite for the pure-Guile Language Server (guile-lsp)."""

import json
import os
import subprocess
import sys
import tempfile
import time

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
LSP_BIN = os.path.join(REPO_ROOT, "lsp", "bin", "guile-lsp")


class LspClient:
    def __init__(self, cmd):
        self.proc = subprocess.Popen(
            cmd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        self.next_id = 1
        self.notifications = []

    def send(self, obj):
        body = json.dumps(obj).encode("utf-8")
        header = f"Content-Length: {len(body)}\r\n\r\n".encode("ascii")
        self.proc.stdin.write(header + body)
        self.proc.stdin.flush()

    def recv(self):
        content_len = None
        while True:
            line = self.proc.stdout.readline()
            if not line:
                stderr = self.proc.stderr.read().decode("utf-8", errors="replace")
                raise RuntimeError(f"LSP server exited prematurely. stderr:\n{stderr}")
            s = line.decode("ascii", errors="replace").strip()
            if s == "":
                if content_len is not None:
                    break
            elif s.lower().startswith("content-length:"):
                content_len = int(s.split(":", 1)[1].strip())
        body = self.proc.stdout.read(content_len)
        return json.loads(body.decode("utf-8"))

    def request(self, method, params):
        rid = self.next_id
        self.next_id += 1
        self.send({"jsonrpc": "2.0", "id": rid, "method": method, "params": params})
        while True:
            msg = self.recv()
            if "id" in msg and msg["id"] == rid:
                if "error" in msg:
                    raise AssertionError(f"RPC error for {method}: {msg['error']}")
                return msg.get("result")
            self.notifications.append(msg)

    def notify(self, method, params):
        self.send({"jsonrpc": "2.0", "method": method, "params": params})

    def wait_diagnostics(self, uri):
        for i, n in enumerate(self.notifications):
            if n.get("method") == "textDocument/publishDiagnostics" and n["params"]["uri"] == uri:
                return self.notifications.pop(i)["params"]["diagnostics"]
        while True:
            msg = self.recv()
            if msg.get("method") == "textDocument/publishDiagnostics" and msg["params"]["uri"] == uri:
                return msg["params"]["diagnostics"]
            self.notifications.append(msg)

    def close(self):
        self.request("shutdown", {})
        self.notify("exit", {})
        rc = self.proc.wait(timeout=5)
        stderr = self.proc.stderr.read().decode("utf-8", errors="replace")
        assert rc == 0, f"Expected exit code 0, got {rc}. stderr:\n{stderr}"


def main():
    with tempfile.TemporaryDirectory() as tmp:
        # Create a 2-module workspace
        mod_dir = os.path.join(tmp, "demo")
        os.makedirs(mod_dir)
        math_path = os.path.join(mod_dir, "math.scm")
        app_path = os.path.join(mod_dir, "app.scm")

        math_src = """(define-module (demo math)
  #:export (add-two square-plus))

;; Adds two numbers together.
(define (add-two x y)
  "Compute the sum of x and y."
  (+ x y))

;; Computes x^2 + bias with a nested helper.
(define (square-plus x bias)
  (define (sq n) (* n n))
  (+ (sq x) bias))
"""
        app_src = """(define-module (demo app)
  #:use-module (srfi srfi-1)
  #:use-module (demo math)
  #:export (run-demo))

(define (run-demo a b)
  (let ((x (add-two a b)))
    (let ((x (* x 2)))
      (+ x (square-plus a 1)))))
"""
        with open(math_path, "w", encoding="utf-8") as f:
            f.write(math_src)
        with open(app_path, "w", encoding="utf-8") as f:
            f.write(app_src)

        math_uri = "file://" + math_path
        app_uri = "file://" + app_path

        client = LspClient([LSP_BIN])
        try:
            # 1. Initialize
            init = client.request("initialize", {
                "processId": os.getpid(),
                "rootUri": "file://" + tmp,
                "capabilities": {},
            })
            caps = init["capabilities"]
            assert caps["hoverProvider"] is True
            assert caps["definitionProvider"] is True
            assert caps["referencesProvider"] is True
            assert caps["documentSymbolProvider"] is True
            assert caps["workspaceSymbolProvider"] is True
            assert caps["documentFormattingProvider"] is True
            assert caps["foldingRangeProvider"] is True
            assert "semanticTokensProvider" in caps
            assert init["serverInfo"]["name"] == "guile-lsp"
            client.notify("initialized", {})
            print("[PASS] 1. initialize & capabilities")

            # 2. didOpen clean multi-file modules -> 0 diagnostics
            client.notify("textDocument/didOpen", {
                "textDocument": {"uri": math_uri, "languageId": "guile", "version": 1, "text": math_src}
            })
            d_math = client.wait_diagnostics(math_uri)
            assert d_math == [], f"Expected 0 diagnostics for math.scm, got: {d_math}"

            client.notify("textDocument/didOpen", {
                "textDocument": {"uri": app_uri, "languageId": "guile", "version": 1, "text": app_src}
            })
            d_app = client.wait_diagnostics(app_uri)
            assert d_app == [], f"Expected 0 diagnostics for app.scm, got: {d_app}"
            print("[PASS] 2. didOpen clean multi-module diagnostics (0 false positives)")

            # 3. Hover (local docstring, cross-file imported, builtin, module path)
            # Hover on `add-two` call in app.scm line 6 col 13
            hv = client.request("textDocument/hover", {
                "textDocument": {"uri": app_uri},
                "position": {"line": 6, "character": 14},
            })
            assert hv and "add-two x y" in hv["contents"]["value"], f"Bad hover: {hv}"
            assert "Compute the sum of x and y." in hv["contents"]["value"], f"Missing docstring: {hv}"
            assert "(demo math)" in hv["contents"]["value"], f"Missing module in hover: {hv}"

            # Hover on builtin `+` in app.scm line 8 col 7
            hv_bi = client.request("textDocument/hover", {
                "textDocument": {"uri": app_uri},
                "position": {"line": 8, "character": 7},
            })
            assert hv_bi and "Sum of zero or more numbers" in hv_bi["contents"]["value"], f"Bad builtin hover: {hv_bi}"
            print("[PASS] 3. hover (cross-file docstring + builtin)")

            # 4. Go-to-Definition (cross-file symbol, shadowed local, module import)
            # 4a. `add-two` -> math.scm line 4
            defn = client.request("textDocument/definition", {
                "textDocument": {"uri": app_uri},
                "position": {"line": 6, "character": 14},
            })
            assert defn["uri"] == math_uri and defn["range"]["start"]["line"] == 4, f"Bad cross-file def: {defn}"

            # 4b. `(demo math)` module import on line 2 -> math.scm line 0
            mdef = client.request("textDocument/definition", {
                "textDocument": {"uri": app_uri},
                "position": {"line": 2, "character": 18},
            })
            assert mdef["uri"] == math_uri and mdef["range"]["start"]["line"] == 0, f"Bad module def: {mdef}"

            # 4c. Shadowed inner `x` on line 8 col 9 -> line 7 (inner let), NOT line 6!
            sdef = client.request("textDocument/definition", {
                "textDocument": {"uri": app_uri},
                "position": {"line": 8, "character": 9},
            })
            assert sdef["uri"] == app_uri and sdef["range"]["start"]["line"] == 7, f"Bad shadowed def: {sdef}"

            # 4d. Outer `x` used inside inner let's init `(* x 2)` on line 7 col 16 -> line 6!
            odef = client.request("textDocument/definition", {
                "textDocument": {"uri": app_uri},
                "position": {"line": 7, "character": 16},
            })
            assert odef["uri"] == app_uri and odef["range"]["start"]["line"] == 6, f"Bad outer let def: {odef}"
            print("[PASS] 4. go-to-definition (cross-file, module path, lexical shadowing)")

            # 5. Find References & Document Highlight
            refs = client.request("textDocument/references", {
                "textDocument": {"uri": math_uri},
                "position": {"line": 4, "character": 10},
                "context": {"includeDeclaration": True},
            })
            ref_uris = {r["uri"] for r in refs}
            assert math_uri in ref_uris and app_uri in ref_uris, f"Expected cross-file refs, got: {refs}"

            # Shadowed local `x` on line 8 should only reference line 7 & line 8, NOT line 6!
            lrefs = client.request("textDocument/references", {
                "textDocument": {"uri": app_uri},
                "position": {"line": 8, "character": 9},
                "context": {"includeDeclaration": True},
            })
            lref_lines = sorted(r["range"]["start"]["line"] for r in lrefs)
            assert lref_lines == [7, 8], f"Expected inner x refs on lines [7, 8], got: {lref_lines}"

            hl = client.request("textDocument/documentHighlight", {
                "textDocument": {"uri": app_uri},
                "position": {"line": 8, "character": 9},
            })
            assert len(hl) == 2
            print("[PASS] 5. find references (cross-file + lexical scope) & documentHighlight")

            # 6. PrepareRename & Rename (shadowing safe + cross-file)
            prep = client.request("textDocument/prepareRename", {
                "textDocument": {"uri": app_uri},
                "position": {"line": 8, "character": 9},
            })
            assert prep["placeholder"] == "x"
            ren = client.request("textDocument/rename", {
                "textDocument": {"uri": app_uri},
                "position": {"line": 8, "character": 9},
                "newName": "doubled",
            })
            edits = ren["changes"][app_uri]
            assert len(edits) == 2 and all(e["newText"] == "doubled" for e in edits)
            print("[PASS] 6. prepareRename & lexically scoped rename")

            # 7. Document Symbols (hierarchical) & Workspace Symbols
            dsym = client.request("textDocument/documentSymbol", {
                "textDocument": {"uri": math_uri},
            })
            names = [s["name"] for s in dsym]
            assert "add-two" in names and "square-plus" in names, f"Bad doc symbols: {dsym}"
            sq_sym = [s for s in dsym if s["name"] == "square-plus"][0]
            assert any(c["name"] == "sq" for c in sq_sym.get("children", [])), f"Missing nested define 'sq': {sq_sym}"

            wsym = client.request("workspace/symbol", {"query": "square"})
            assert any(s["name"] == "square-plus" for s in wsym), f"Missing workspace symbol: {wsym}"
            print("[PASS] 7. documentSymbol (nested internal defines) & workspace/symbol")

            # 8. Completion (local, imported, builtin, module names)
            comp = client.request("textDocument/completion", {
                "textDocument": {"uri": app_uri},
                "position": {"line": 6, "character": 15},  # prefix "add"
            })
            clabels = [c["label"] for c in comp]
            assert "add-two" in clabels, f"Expected add-two in completion, got: {clabels[:20]}"

            # Module completion on #:use-module line
            mcomp = client.request("textDocument/completion", {
                "textDocument": {"uri": app_uri},
                "position": {"line": 2, "character": 16},  # inside #:use-module (de...
            })
            assert any("demo math" in c["label"] for c in mcomp), f"Missing module completion: {mcomp[:10]}"
            print("[PASS] 8. completion (imported symbols + module paths)")

            # 9. Signature Help
            sh = client.request("textDocument/signatureHelp", {
                "textDocument": {"uri": app_uri},
                "position": {"line": 6, "character": 22},  # 2nd arg `b` in `(add-two a b)`
            })
            assert sh and "(add-two x y)" in sh["signatures"][0]["label"], f"Bad sig help: {sh}"
            assert sh["activeParameter"] == 1, f"Expected activeParameter=1, got: {sh}"
            print("[PASS] 9. signatureHelp (active signature & active parameter)")

            # 10. Formatting
            messy_uri = "file://" + os.path.join(tmp, "messy.scm")
            messy_src = "(define (foo x)\n(let ((y (+ x 1)))\n(+ x y)))\n"
            client.notify("textDocument/didOpen", {
                "textDocument": {"uri": messy_uri, "languageId": "guile", "version": 1, "text": messy_src}
            })
            client.wait_diagnostics(messy_uri)
            fmts = client.request("textDocument/formatting", {
                "textDocument": {"uri": messy_uri},
                "options": {"tabSize": 2, "insertSpaces": True},
            })
            assert len(fmts) == 1
            expected_fmt = "(define (foo x)\n  (let ((y (+ x 1)))\n    (+ x y)))\n"
            assert fmts[0]["newText"] == expected_fmt, f"Unexpected format:\n{fmts[0]['newText']!r}"
            print("[PASS] 10. formatting")

            # 11. Folding Ranges & Semantic Tokens
            folds = client.request("textDocument/foldingRange", {"textDocument": {"uri": math_uri}})
            assert len(folds) >= 2
            sem = client.request("textDocument/semanticTokens/full", {"textDocument": {"uri": math_uri}})
            assert len(sem["data"]) > 0 and len(sem["data"]) % 5 == 0
            print("[PASS] 11. foldingRange & semanticTokens/full")

            # 12. Diagnostics for syntax errors, duplicates, arity mismatch, unbound vars
            bad_uri = "file://" + os.path.join(tmp, "bad.scm")
            bad_src = """(define (dup x x)
  (cons 1)
  (+ x nonexistent-var)
  (let ((a 1))
    (+ a 2)
"""
            client.notify("textDocument/didOpen", {
                "textDocument": {"uri": bad_uri, "languageId": "guile", "version": 1, "text": bad_src}
            })
            bdiags = client.wait_diagnostics(bad_uri)
            codes = {d["code"] for d in bdiags}
            assert "W0001" in codes, f"Missing duplicate param W0001: {bdiags}"
            assert "W0002" in codes, f"Missing arity mismatch W0002: {bdiags}"
            assert "W0003" in codes, f"Missing unbound var W0003: {bdiags}"
            assert "E0005" in codes, f"Missing unclosed paren E0005: {bdiags}"
            print("[PASS] 12. diagnostics (E0005 unclosed, W0001 dup, W0002 arity, W0003 unbound)")

            # 13. Dogfood on guile-lsp's own server.scm!
            self_path = os.path.join(REPO_ROOT, "lsp", "guile-lsp", "server.scm")
            self_src = open(self_path, "r", encoding="utf-8").read()
            self_uri = "file://" + self_path
            t0 = time.perf_counter()
            client.notify("textDocument/didOpen", {
                "textDocument": {"uri": self_uri, "languageId": "guile", "version": 1, "text": self_src}
            })
            self_diags = client.wait_diagnostics(self_uri)
            dt_ms = (time.perf_counter() - t0) * 1000.0
            errs = [d for d in self_diags if d["severity"] == 1]
            assert errs == [], f"Syntax errors on self server.scm: {errs}"
            print(f"[PASS] 13. self-dogfood on server.scm ({len(self_src)} bytes analyzed in {dt_ms:.1f} ms, 0 syntax errors)")

            # 14. Go-to-Definition on Guile builtins & stdlib (command-line, hash-ref, cdr, string-join, define-module, define-record-type, read-line)
            bi_uri = "file://" + os.path.join(tmp, "builtins_jump.scm")
            bi_src = """(define-module (demo builtins)
  #:use-module (srfi srfi-9)
  #:use-module (srfi srfi-13)
  #:use-module (ice-9 rdelim))

(define-record-type <pt>
  (make-pt x y)
  pt?
  (x pt-x)
  (y pt-y))

(define (check-bi ht p)
  (let ((args (command-line))
        (ln (read-line p)))
    (string-join (cdr args) (hash-ref ht "sep" ln))))
"""
            client.notify("textDocument/didOpen", {
                "textDocument": {"uri": bi_uri, "languageId": "guile", "version": 1, "text": bi_src}
            })
            bi_diags = client.wait_diagnostics(bi_uri)
            assert bi_diags == [], f"Unexpected diagnostics on builtins_jump.scm: {bi_diags}"

            # `define-record-type` on line 5 col 5 -> srfi/srfi-9.scm
            is_ext_guile = bool(os.environ.get("GUILE_BIN"))
            drt_def = client.request("textDocument/definition", {
                "textDocument": {"uri": bi_uri},
                "position": {"line": 5, "character": 5},
            })
            assert drt_def and drt_def["uri"].endswith("srfi/srfi-9.scm"), f"Bad define-record-type def: {drt_def}"
            if not is_ext_guile:
                assert drt_def["range"]["start"]["line"] == 65, f"Bad define-record-type line: {drt_def}"

            # `command-line` on line 12 col 17 -> src/options.cpp (or boot-9.scm on GNU Guile)
            cl_def = client.request("textDocument/definition", {
                "textDocument": {"uri": bi_uri},
                "position": {"line": 12, "character": 17},
            })
            if not is_ext_guile:
                assert cl_def and cl_def["uri"].endswith("src/options.cpp"), f"Bad command-line def: {cl_def}"

            # `read-line` on line 13 col 15 -> ice-9/rdelim.scm
            rl_def = client.request("textDocument/definition", {
                "textDocument": {"uri": bi_uri},
                "position": {"line": 13, "character": 15},
            })
            assert rl_def and rl_def["uri"].endswith("ice-9/rdelim.scm"), f"Bad read-line def: {rl_def}"

            if not is_ext_guile:
                # `cdr` on line 14 col 19 -> src/list.cpp
                cdr_def = client.request("textDocument/definition", {
                    "textDocument": {"uri": bi_uri},
                    "position": {"line": 14, "character": 19},
                })
                assert cdr_def and cdr_def["uri"].endswith("src/list.cpp"), f"Bad cdr def: {cdr_def}"

                # `hash-ref` on line 14 col 32 -> src/hashtab.cpp
                hr_def = client.request("textDocument/definition", {
                    "textDocument": {"uri": bi_uri},
                    "position": {"line": 14, "character": 32},
                })
                assert hr_def and hr_def["uri"].endswith("src/hashtab.cpp"), f"Bad hash-ref def: {hr_def}"

                # `string-join` (re-exported from srfi-13) on line 14 col 8 -> src/srfi13.cpp
                sj_def = client.request("textDocument/definition", {
                    "textDocument": {"uri": bi_uri},
                    "position": {"line": 14, "character": 8},
                })
                assert sj_def and sj_def["uri"].endswith("src/srfi13.cpp"), f"Bad string-join def: {sj_def}"

            # `define-module` on line 0 col 4 -> ice-9/boot-9.scm
            dm_def = client.request("textDocument/definition", {
                "textDocument": {"uri": bi_uri},
                "position": {"line": 0, "character": 4},
            })
            assert dm_def and dm_def["uri"].endswith("ice-9/boot-9.scm"), f"Bad define-module def: {dm_def}"
            print("[PASS] 14. go-to-definition on Guile builtins & stdlib (define-record-type, command-line, read-line, cdr, hash-ref, string-join, define-module)")

            # 15. Wave 10 regressions: UTF-16 columns after CJK, #; before ), macro decl ref/rename, empty didChange, .. module traversal
            w10_uri = "file://" + os.path.join(tmp, "w10_regress.scm")
            w10_src = """(define s "中文") (define target-x 42)
(list #; a '#; b c)
(define-macro (w10-mac v) v)
(w10-mac target-x)
(use-modules (.. main))
"""
            client.notify("textDocument/didOpen", {
                "textDocument": {"uri": w10_uri, "languageId": "guile", "version": 1, "text": w10_src}
            })
            w10_diags = client.wait_diagnostics(w10_uri)
            w10_errs = [d for d in w10_diags if d["severity"] == 1]
            assert w10_errs == [], f"Unexpected syntax errors on #; before ')': {w10_errs}"

            # Hover on `target-x` on line 0: UTF-16 offset is 26 (not UTF-8 byte offset 30)
            w10_hover = client.request("textDocument/hover", {
                "textDocument": {"uri": w10_uri},
                "position": {"line": 0, "character": 26},
            })
            assert w10_hover and "target-x" in w10_hover["contents"]["value"], f"Bad UTF-16 hover after CJK: {w10_hover}"

            # Rename `w10-mac` from call site on line 3 col 2 must include BOTH declaration (line 2) & call site (line 3)
            w10_ren = client.request("textDocument/rename", {
                "textDocument": {"uri": w10_uri},
                "position": {"line": 3, "character": 2},
                "newName": "w10-mac-v2",
            })
            assert w10_ren and w10_uri in w10_ren["changes"], f"Bad macro rename: {w10_ren}"
            ren_lines = sorted(e["range"]["start"]["line"] for e in w10_ren["changes"][w10_uri])
            assert ren_lines == [2, 3], f"Macro rename missed declaration or call site: {ren_lines}"

            # Empty contentChanges in didChange must NOT wipe the document
            client.notify("textDocument/didChange", {
                "textDocument": {"uri": w10_uri, "version": 2},
                "contentChanges": [],
            })
            w10_hover2 = client.request("textDocument/hover", {
                "textDocument": {"uri": w10_uri},
                "position": {"line": 0, "character": 26},
            })
            assert w10_hover2 and "target-x" in w10_hover2["contents"]["value"], f"Empty didChange wiped doc: {w10_hover2}"

            # Path traversal `(use-modules (.. main))` must NOT resolve outside workspace
            w10_trav = client.request("textDocument/definition", {
                "textDocument": {"uri": w10_uri},
                "position": {"line": 4, "character": 16},
            })
            assert w10_trav is None, f"Path traversal module resolved unexpectedly: {w10_trav}"
            print("[PASS] 15. Wave 10 regressions (UTF-16 CJK cols, #; before ), macro decl rename, empty didChange, .. traversal block)")

            # 16. Clean shutdown
            client.close()
            print("[PASS] 16. shutdown & exit (rc=0)")
        finally:
            if client.proc.poll() is None:
                client.proc.kill()

        # 17. Protocol lifecycle (-32002 before initialize, no reply to notification, strict JSON, frame-desync)
        c17 = LspClient([LSP_BIN])
        try:
            # Notification before initialize must produce NO reply
            c17.notify("textDocument/didOpen", {"textDocument": {"uri": "file:///x.scm", "text": ""}})
            # Request before initialize must return -32002
            c17.send({"jsonrpc": "2.0", "id": 1, "method": "textDocument/hover", "params": {}})
            r_pre = c17.recv()
            assert r_pre.get("id") == 1 and r_pre.get("error", {}).get("code") == -32002, f"Expected -32002: {r_pre}"

            # Strict RFC 8259 JSON parse rejection (trailing comma & 1e9999 overflow)
            for bad_json in [b'{"jsonrpc":"2.0","id":2,"method":"initialize",}', b'{"jsonrpc":"2.0","id":3,"x":1e9999}']:
                c17.proc.stdin.write(f"Content-Length: {len(bad_json)}\r\n\r\n".encode("ascii") + bad_json)
                c17.proc.stdin.flush()
                r_err = c17.recv()
                assert r_err.get("error", {}).get("code") == -32700, f"Expected -32700 for {bad_json}: {r_err}"

            # Initialize normally, then send request-method WITHOUT id (notification) -> must NOT reply
            c17.request("initialize", {"rootUri": "file://" + tmp, "capabilities": {}})
            c17.notify("textDocument/hover", {"textDocument": {"uri": "file:///nope.scm"}, "position": {"line": 0, "character": 0}})
            # Send a real request right after; first message received must be its response (id matches)
            ws_res = c17.request("workspace/symbol", {"query": "zzz_no_match"})
            assert ws_res == [], f"Unexpected response after notification-style hover: {ws_res}"

            # Invalid Content-Length returns -32600 while keeping server alive for subsequent valid frames
            c17.proc.stdin.write(b"Content-Length: notanumber\r\n\r\n")
            c17.proc.stdin.flush()
            r_inv = c17.recv()
            assert r_inv.get("error", {}).get("code") == -32600, f"Expected -32600 on invalid header: {r_inv}"
            assert c17.request("workspace/symbol", {"query": "zzz_no_match"}) == []

            # True frame desync (>64 headers without blank line) returns -32600 and closes cleanly
            c17.proc.stdin.write(b"X-Spam: 1\r\n" * 70)
            c17.proc.stdin.flush()
            r_desync = c17.recv()
            assert r_desync.get("error", {}).get("code") == -32600, f"Expected -32600 on frame desync: {r_desync}"
            rc_desync = c17.proc.wait(timeout=5)
            assert rc_desync in (0, 1), f"Unexpected rc after frame desync: {rc_desync}"
            print("[PASS] 17. protocol lifecycle (-32002, strict JSON/1e9999, no-id notification, frame-desync)")
        finally:
            if c17.proc.poll() is None:
                c17.proc.kill()

        # 18–23: Comprehensive analyzer, cross-module rename, completion, signature, format, semanticTokens tests
        mod_ren = os.path.join(tmp, "ren")
        mod_cyc = os.path.join(tmp, "cyc")
        os.makedirs(mod_ren)
        os.makedirs(mod_cyc)
        ren_a_path = os.path.join(mod_ren, "a.scm")
        ren_b_path = os.path.join(mod_ren, "b.scm")
        ren_c_path = os.path.join(mod_ren, "c.scm")
        ren_d_path = os.path.join(mod_ren, "d.scm")
        cyc_a_path = os.path.join(mod_cyc, "a.scm")
        cyc_b_path = os.path.join(mod_cyc, "b.scm")
        priv_path = os.path.join(mod_ren, "priv.scm")

        ren_a_src = "(define-module (ren a)\n  #:export (foo))\n(define (foo x) (+ x 1))\n"
        ren_b_src = "(define-module (ren b)\n  #:use-module (ren a)\n  #:re-export (foo))\n"
        ren_c_src = (
            "(define-module (ren c)\n"
            "  #:use-module ((ren a) #:prefix p:)\n"
            "  #:use-module ((ren a) #:select ((foo . aliased-foo))))\n"
            "(define (use-c v) (+ (p:foo v) (aliased-foo v)))\n"
        )
        ren_d_src = "(define-module (ren d)\n  #:use-module (ren b))\n(define (use-d v) (foo v))\n"
        cyc_a_src = "(define-module (cyc a) #:use-module (cyc b) #:export (fa))\n(define (fa x) (fb x))\n"
        cyc_b_src = "(define-module (cyc b) #:use-module (cyc a) #:export (fb))\n(define (fb x) (fa x))\n"
        priv_src = "(define-module (ren priv))\n(define (secret x) x)\n"

        for pth, content in [
            (ren_a_path, ren_a_src), (ren_b_path, ren_b_src), (ren_c_path, ren_c_src),
            (ren_d_path, ren_d_src), (cyc_a_path, cyc_a_src), (cyc_b_path, cyc_b_src),
            (priv_path, priv_src),
        ]:
            with open(pth, "w", encoding="utf-8") as f:
                f.write(content)

        c2 = LspClient([LSP_BIN])
        try:
            c2.request("initialize", {"rootUri": "file://" + tmp, "capabilities": {}})
            c2.notify("initialized", {})

            # 18. Builtins, arities, analyzer forms, lexical shadowing, 1e9999 & leading `|`
            forms_uri = "file://" + os.path.join(tmp, "forms_check.scm")
            forms_src = """(define-module (demo forms)
  #:pure
  #:use-module (srfi srfi-1)
  #:use-module (ice-9 match)
  #:replace (f-core)
  #:export (f-core f-opt))

(define v #(a b c))
(define huge 1e9999)
(define | logior)
(define (f-core x)
  (and (char<=? #\\a #\\b #\\c)
       (= 1 1 1)
       (string=? "a" "a" "a")
       (floor x)
       (gcd 4 6)
       (lstat ".")
       (vector->list v 0 2)
       (reverse! (list 1 2))
       (| 1 2)))
(define* (f-opt x #:optional (y (+ x 1)) :key (z (* y 2)))
  (+ x y z))
(define ((curried a) a) (+ a 1))
(define-values (dv1 dv2) (values 1 2))
(define-immutable-record-type <pt> (make-pt x y) pt? (x pt-x) (y pt-y))
(define (use-match m)
  (match m
    ((? number? n) (+ n dv1 dv2))
    ((= car h) h)
    (`(tag ,p ,q) (=> fail) (if (> p q) p (fail)))
    (_ (pt-x (make-pt 1 2)))))
(define-class <box> ()
  (val #:accessor box-val #:init-thunk (lambda () 0)))
(define-method (show (b <box>))
  (list (box-val b) (next-method)))
(defmacro m-rest args `(list ,@args))
(define (use-m) (m-rest 1 2))
"""
            c2.notify("textDocument/didOpen", {
                "textDocument": {"uri": forms_uri, "languageId": "guile", "version": 1, "text": forms_src}
            })
            fdiags = c2.wait_diagnostics(forms_uri)
            assert fdiags == [], f"Unexpected diagnostics on forms_check.scm: {fdiags}"

            # Rename with newName = "1e9999" must return None cleanly (no crash)
            bad_ren = c2.request("textDocument/rename", {
                "textDocument": {"uri": forms_uri},
                "position": {"line": 8, "character": 8},
                "newName": "1e9999",
            })
            assert bad_ren is None, f"Rename to 1e9999 should return None: {bad_ren}"

            # Lexical shadowing of `while` + duplicate W0001 in letrec/do/let-values/internal define
            sh_uri = "file://" + os.path.join(tmp, "shadow_dups.scm")
            sh_src = """(define (test-shadow)
  (let ((while (lambda (x) x)))
    (while unbound_inside_shadowed_while))
  (letrec ((a 1) (a 2)) a)
  (do ((i 0 (+ i 1)) (i 1 (+ i 1))) ((> i 2) i))
  (let-values (((u v) (values 1 2)) ((u w) (values 3 4))) (+ u v w))
  (define k 1)
  (define k 2)
  k)
"""
            c2.notify("textDocument/didOpen", {
                "textDocument": {"uri": sh_uri, "languageId": "guile", "version": 1, "text": sh_src}
            })
            sh_diags = c2.wait_diagnostics(sh_uri)
            w3s = [d for d in sh_diags if d["code"] == "W0003" and "unbound_inside_shadowed_while" in d["message"]]
            w1s = [d for d in sh_diags if d["code"] == "W0001"]
            assert len(w3s) == 1, f"Shadowed while missed W0003: {sh_diags}"
            assert len(w1s) == 4, f"Expected 4 W0001 dups (letrec/do/let-values/internal), got {len(w1s)}: {sh_diags}"
            print("[PASS] 18. core builtins, arities, modern forms, shadowing, 1e9999, leading `|`, W0001")

            # 19. Cross-module rename (#:prefix, #:select, #:re-export, #:export), cyclic modules, private module
            ren_a_uri = "file://" + ren_a_path
            ren_b_uri = "file://" + ren_b_path
            ren_c_uri = "file://" + ren_c_path
            ren_d_uri = "file://" + ren_d_path
            for u, s in [(ren_a_uri, ren_a_src), (ren_b_uri, ren_b_src), (ren_c_uri, ren_c_src), (ren_d_uri, ren_d_src)]:
                c2.notify("textDocument/didOpen", {
                    "textDocument": {"uri": u, "languageId": "guile", "version": 1, "text": s}
                })
                ds = c2.wait_diagnostics(u)
                assert ds == [], f"Unexpected diagnostics in {u}: {ds}"

            # prepareRename on `p:foo` in ren/c.scm (line 3 col 22) -> placeholder "foo", start col 24 (after "p:")
            prep_pfx = c2.request("textDocument/prepareRename", {
                "textDocument": {"uri": ren_c_uri},
                "position": {"line": 3, "character": 22},
            })
            assert prep_pfx and prep_pfx["placeholder"] == "foo", f"Bad prepareRename on #:prefix ref: {prep_pfx}"
            assert prep_pfx["range"]["start"]["character"] == 24, f"Expected start after 'p:': {prep_pfx}"

            # prepareRename on `aliased-foo` in ren/c.scm (line 3 col 33) -> None (refuse unsafe alias rename)
            prep_alias = c2.request("textDocument/prepareRename", {
                "textDocument": {"uri": ren_c_uri},
                "position": {"line": 3, "character": 33},
            })
            assert prep_alias is None, f"Should refuse prepareRename on #:select alias: {prep_alias}"

            # Rename `p:foo` passing `p:bar` -> must strip prefix, NOT emit `p:p:bar`, and update all 4 files!
            ren_res = c2.request("textDocument/rename", {
                "textDocument": {"uri": ren_c_uri},
                "position": {"line": 3, "character": 22},
                "newName": "p:bar",
            })
            assert ren_res and "changes" in ren_res, f"Bad cross-module rename: {ren_res}"
            ch = ren_res["changes"]
            assert set(ch.keys()) == {ren_a_uri, ren_b_uri, ren_c_uri, ren_d_uri}, f"Missing files in rename: {ch}"
            # ren/a.scm: both #:export (line 1) and define (line 2) become "bar"
            assert sorted((e["range"]["start"]["line"], e["newText"]) for e in ch[ren_a_uri]) == [(1, "bar"), (2, "bar")], ch[ren_a_uri]
            # ren/b.scm: #:re-export (line 2) becomes "bar"
            assert [(e["range"]["start"]["line"], e["newText"]) for e in ch[ren_b_uri]] == [(2, "bar")], ch[ren_b_uri]
            # ren/c.scm: #:select ((foo . aliased-foo)) line 2 becomes "bar", call (p:foo v) line 3 becomes "p:bar" (NOT p:p:bar!)
            assert sorted((e["range"]["start"]["line"], e["newText"]) for e in ch[ren_c_uri]) == [(2, "bar"), (3, "p:bar")], ch[ren_c_uri]
            # ren/d.scm: call (foo v) line 2 becomes "bar"
            assert [(e["range"]["start"]["line"], e["newText"]) for e in ch[ren_d_uri]] == [(2, "bar")], ch[ren_d_uri]

            # Cyclic imports & non-leaking private module
            cyc_a_uri = "file://" + cyc_a_path
            c2.notify("textDocument/didOpen", {
                "textDocument": {"uri": cyc_a_uri, "languageId": "guile", "version": 1, "text": cyc_a_src}
            })
            assert c2.wait_diagnostics(cyc_a_uri) == [], "Cyclic import produced false diagnostics"

            imp_priv_uri = "file://" + os.path.join(tmp, "imp_priv.scm")
            c2.notify("textDocument/didOpen", {
                "textDocument": {"uri": imp_priv_uri, "languageId": "guile", "version": 1,
                                 "text": "(use-modules (ren priv))\n(secret 1)\n"}
            })
            p_diags = c2.wait_diagnostics(imp_priv_uri)
            assert any(d["code"] == "W0003" and "secret" in d["message"] for d in p_diags), f"Private binding leaked: {p_diags}"
            print("[PASS] 19. cross-module rename (#:prefix/#:select/#:re-export/#:export), cyclic modules, private isolation")

            # 20. Completion: local let variable & multi-line module path with textEdit
            comp_uri = "file://" + os.path.join(tmp, "comp_test.scm")
            comp_src = "(use-modules\n  (ren ))\n(define (f)\n  (let ((my-local-alpha 1))\n    my-loc))\n"
            c2.notify("textDocument/didOpen", {
                "textDocument": {"uri": comp_uri, "languageId": "guile", "version": 1, "text": comp_src}
            })
            c2.wait_diagnostics(comp_uri)
            # Multi-line module completion inside `(ren |)` on line 1 col 7
            mcomp = c2.request("textDocument/completion", {
                "textDocument": {"uri": comp_uri},
                "position": {"line": 1, "character": 7},
            })
            ren_a_items = [it for it in mcomp if it["label"] == "ren a"]
            assert ren_a_items and "textEdit" in ren_a_items[0], f"Missing multi-line module textEdit: {ren_a_items}"
            assert ren_a_items[0]["textEdit"]["range"]["start"] == {"line": 1, "character": 3}, ren_a_items[0]["textEdit"]
            # Local let variable completion on line 4 col 10 (`my-loc`)
            lcomp = c2.request("textDocument/completion", {
                "textDocument": {"uri": comp_uri},
                "position": {"line": 4, "character": 10},
            })
            assert any(it["label"] == "my-local-alpha" for it in lcomp), f"Missing local let completion: {[i['label'] for i in lcomp]}"
            print("[PASS] 20. completion (local let scope + multi-line module path textEdit)")

            # 21. Signature help boundaries & define* extended formals
            sig_uri = "file://" + os.path.join(tmp, "sig_test.scm")
            sig_src = "(define* (opt-fn a #:optional (b 10) #:key (c 20)) (+ a b c))\n(opt-fn 1 2)\n"
            c2.notify("textDocument/didOpen", {
                "textDocument": {"uri": sig_uri, "languageId": "guile", "version": 1, "text": sig_src}
            })
            c2.wait_diagnostics(sig_uri)
            # Before '(' (col 0) and after ')' (col 12) must return None
            assert c2.request("textDocument/signatureHelp", {"textDocument": {"uri": sig_uri}, "position": {"line": 1, "character": 0}}) is None
            assert c2.request("textDocument/signatureHelp", {"textDocument": {"uri": sig_uri}, "position": {"line": 1, "character": 12}}) is None
            # Inside call on second arg `2` (col 10)
            sh_res = c2.request("textDocument/signatureHelp", {"textDocument": {"uri": sig_uri}, "position": {"line": 1, "character": 10}})
            assert sh_res and sh_res["activeParameter"] == 1, f"Bad signatureHelp activeParameter: {sh_res}"
            plabels = [p["label"] for p in sh_res["signatures"][0]["parameters"]]
            assert plabels == ["a", "[b]", "[c]"], f"Extended formals leaked marker keywords: {plabels}"
            print("[PASS] 21. signatureHelp (strict paren boundaries + define* extended formals)")

            # 22. Formatting (CJK, #;, a|b, CRLF) & scoped rangeFormatting
            fmt_uri = "file://" + os.path.join(tmp, "fmt_test.scm")
            fmt_src = "(define (f x)\r\n(+ x 1)\r\n(+ x 2))\r\n"
            c2.notify("textDocument/didOpen", {
                "textDocument": {"uri": fmt_uri, "languageId": "guile", "version": 1, "text": fmt_src}
            })
            c2.wait_diagnostics(fmt_uri)
            # Range formatting for line 1 only (end={line:2, character:0} excludes line 2)
            rfmt = c2.request("textDocument/rangeFormatting", {
                "textDocument": {"uri": fmt_uri},
                "range": {"start": {"line": 1, "character": 0}, "end": {"line": 2, "character": 0}},
                "options": {"tabSize": 2, "insertSpaces": True},
            })
            assert len(rfmt) == 1, f"Expected 1 scoped edit: {rfmt}"
            assert rfmt[0]["range"] == {"start": {"line": 1, "character": 0}, "end": {"line": 1, "character": 7}}, rfmt[0]
            assert rfmt[0]["newText"] == "  (+ x 1)", rfmt[0]
            # Full formatting preserves CRLF and ends at exact EOF (line 3, char 0)
            ffmt = c2.request("textDocument/formatting", {
                "textDocument": {"uri": fmt_uri},
                "options": {"tabSize": 2, "insertSpaces": True},
            })
            assert len(ffmt) == 1 and "\r\n" in ffmt[0]["newText"], f"CRLF lost: {ffmt}"
            assert ffmt[0]["range"]["end"] == {"line": 3, "character": 0}, ffmt[0]["range"]
            # CJK column alignment & #; / mid-id | formatting
            cjk_fmt_uri = "file://" + os.path.join(tmp, "cjk_fmt.scm")
            cjk_fmt_src = '(list "中文"\n"下一行")\n(list #;(a b)\n1)\n(define a|b\n1)\n'
            c2.notify("textDocument/didOpen", {
                "textDocument": {"uri": cjk_fmt_uri, "languageId": "guile", "version": 1, "text": cjk_fmt_src}
            })
            c2.wait_diagnostics(cjk_fmt_uri)
            cfmt = c2.request("textDocument/formatting", {
                "textDocument": {"uri": cjk_fmt_uri},
                "options": {"tabSize": 2, "insertSpaces": True},
            })
            expected_cjk = '(list "中文"\n      "下一行")\n(list #;(a b)\n      1)\n(define a|b\n  1)\n'
            assert len(cfmt) == 1 and cfmt[0]["newText"] == expected_cjk, f"Bad CJK/#;/| format: {cfmt}"
            print("[PASS] 22. formatting (CJK cols, #;, a|b, CRLF, exact EOF) & scoped rangeFormatting")

            # 23. documentSymbol non-empty name, foldingRange trailing comments, semanticTokens #; & quoted special forms, watched files filter
            misc_uri = "file://" + os.path.join(tmp, "misc_test.scm")
            misc_src = "(define || 1) ; trailing 1\n(define y 2) ; trailing 2\n#;(define dead 3)\n(define q '(define not-kw 4))\n"
            c2.notify("textDocument/didOpen", {
                "textDocument": {"uri": misc_uri, "languageId": "guile", "version": 1, "text": misc_src}
            })
            c2.wait_diagnostics(misc_uri)
            dsyms = c2.request("textDocument/documentSymbol", {"textDocument": {"uri": misc_uri}})
            assert all(s["name"].strip() != "" for s in dsyms), f"Empty documentSymbol name: {dsyms}"
            folds = c2.request("textDocument/foldingRange", {"textDocument": {"uri": misc_uri}})
            assert not any(f.get("kind") == "comment" for f in folds), f"Trailing inline comments folded: {folds}"
            stoks = c2.request("textDocument/semanticTokens/full", {"textDocument": {"uri": misc_uri}})
            # Decode delta-encoded semantic tokens
            decoded = []
            ln, col = 0, 0
            data = stoks["data"]
            for i in range(0, len(data), 5):
                dl, dc, length, tt, mod = data[i:i+5]
                ln += dl
                col = (col + dc) if dl == 0 else dc
                decoded.append((ln, col, length, tt, mod))
            # Line 2 `#;(define dead 3)` must be comment (tt=7), with NO live keyword/var tokens inside it
            line2_toks = [t for t in decoded if t[0] == 2]
            assert line2_toks and all(t[3] == 7 for t in line2_toks), f"Datum comment not highlighted as comment: {line2_toks}"
            # Line 3 `(define q '(define not-kw 4))`: quoted `define` at col 12 must NOT be highlighted as keyword (tt=0)
            quoted_def = [t for t in decoded if t[0] == 3 and t[1] == 12]
            assert quoted_def == [], f"Quoted special form highlighted as keyword: {quoted_def}"
            # didChangeWatchedFiles with non-Scheme .txt file must be ignored cleanly
            txt_path = os.path.join(tmp, "notes.txt")
            with open(txt_path, "w") as f:
                f.write("not scheme ((((")
            c2.notify("workspace/didChangeWatchedFiles", {
                "changes": [{"uri": "file://" + txt_path, "type": 1}]
            })
            # Ensure server is still responsive
            assert c2.request("workspace/symbol", {"query": "f-core"}) != []
            print("[PASS] 23. documentSymbol non-empty, foldingRange inline comments, semanticTokens #;/quote, watchedFiles filter")

            # 24. Post-audit LSP edge cases: rangeFormatting OOB/inverted, #:select no module completion,
            #     half-open #; + non-overlapping nested #; semanticTokens, when/cond/parameterize internal defines,
            #     and watched-file dependent diagnostics refresh
            edge_uri = "file://" + os.path.join(tmp, "edge_post_audit.scm")
            edge_src = (
                "(define bar 1)\n"
                "#;(foo)bar\n"
                "#;(x #;y)\n"
                "(define (ctrl-defs a)\n"
                "  (when a (define w 10) (+ w 1))\n"
                "  (unless a (define u 20) (+ u 2))\n"
                "  (cond (a (define c 30) (+ c 3)) (else 0))\n"
                "  (case a ((1) (define k 40) (+ k 4)) (else 0))\n"
                "  (parameterize ((current-output-port (open-output-string))) (display 1)))\n"
                "(use-modules ((ren a) #:select (f)))\n"
            )
            c2.notify("textDocument/didOpen", {
                "textDocument": {"uri": edge_uri, "languageId": "guile", "version": 1, "text": edge_src}
            })
            edge_diags = c2.wait_diagnostics(edge_uri)
            assert edge_diags == [], f"Unexpected diagnostics on edge_post_audit.scm: {edge_diags}"

            # OOB & inverted rangeFormatting must return [] and NEVER delete document lines
            rfmt_oob = c2.request("textDocument/rangeFormatting", {
                "textDocument": {"uri": edge_uri},
                "range": {"start": {"line": 50, "character": 0}, "end": {"line": 55, "character": 0}},
                "options": {"tabSize": 2, "insertSpaces": True},
            })
            rfmt_inv = c2.request("textDocument/rangeFormatting", {
                "textDocument": {"uri": edge_uri},
                "range": {"start": {"line": 3, "character": 0}, "end": {"line": 1, "character": 0}},
                "options": {"tabSize": 2, "insertSpaces": True},
            })
            assert rfmt_oob == [] and rfmt_inv == [], f"OOB/inverted rangeFormatting emitted destructive edit: {rfmt_oob} / {rfmt_inv}"

            # Inside #:select (f|) on line 9 col 33 must NOT suggest module-path items like "ren a"
            sel_comp = c2.request("textDocument/completion", {
                "textDocument": {"uri": edge_uri},
                "position": {"line": 9, "character": 33},
            })
            assert not any(it.get("kind") == 9 for it in sel_comp), f"Module completion leaked inside #:select: {sel_comp}"

            # Semantic tokens: `bar` immediately after `#;(foo)` on line 1 MUST be highlighted,
            # and nested `#;(x #;y)` on line 2 MUST NOT emit overlapping spans!
            etoks = c2.request("textDocument/semanticTokens/full", {"textDocument": {"uri": edge_uri}})
            edec = []
            eln, ecol = 0, 0
            edata = etoks["data"]
            for i in range(0, len(edata), 5):
                dl, dc, length, tt, mod = edata[i:i+5]
                eln += dl
                ecol = (ecol + dc) if dl == 0 else dc
                edec.append((eln, ecol, length, tt, mod))
            # Check strict non-overlap across entire token stream
            for a, b in zip(edec, edec[1:]):
                assert (a[0] < b[0]) or (a[0] == b[0] and a[1] + a[2] <= b[1]), f"Overlapping semantic tokens: {a} vs {b}"
            # Line 1 col 7..10 is `bar` (variable, tt=4)
            assert any(t[0] == 1 and t[1] == 7 and t[2] == 3 and t[3] == 4 for t in edec), f"Token after #;(foo) suppressed: {[t for t in edec if t[0] == 1]}"

            # Watched-file disk update refreshes diagnostics of open importer
            watch_mod_path = os.path.join(mod_ren, "watched.scm")
            watch_mod_uri = "file://" + watch_mod_path
            with open(watch_mod_path, "w", encoding="utf-8") as f:
                f.write("(define-module (ren watched) #:export (wfn))\n(define (wfn x) x)\n")
            watch_imp_uri = "file://" + os.path.join(tmp, "watch_importer.scm")
            c2.notify("textDocument/didOpen", {
                "textDocument": {"uri": watch_imp_uri, "languageId": "guile", "version": 1,
                                 "text": "(use-modules (ren watched))\n(wfn 1)\n"}
            })
            assert c2.wait_diagnostics(watch_imp_uri) == []
            # Remove export `wfn` on disk and send didChangeWatchedFiles -> open importer must receive W0003!
            with open(watch_mod_path, "w", encoding="utf-8") as f:
                f.write("(define-module (ren watched))\n(define (wfn x) x)\n")
            c2.notify("workspace/didChangeWatchedFiles", {
                "changes": [{"uri": watch_mod_uri, "type": 2}]
            })
            w_diags_after = c2.wait_diagnostics(watch_imp_uri)
            assert any(d["code"] == "W0003" and "wfn" in d["message"] for d in w_diags_after), f"Watched file did not refresh importer diags: {w_diags_after}"
            # Core special form names defined at top-level must NOT break earlier core forms,
            # and Guile 1.8 standalone '|' with trailing comment/string/second '|' must parse cleanly
            edge2_uri = "file://" + os.path.join(tmp, "edge2_post_audit.scm")
            edge2_src = (
                "(define (foo-let) (let ((a 1)) a))\n"
                "(define (let x) x)\n"
                "(define | logior) ; a | b\n"
                "(define pipe-str \"|\")\n"
                "(define (use-pipes) (+ (| 1 2) (| 3 4)))\n"
            )
            c2.notify("textDocument/didOpen", {
                "textDocument": {"uri": edge2_uri, "languageId": "guile", "version": 1, "text": edge2_src}
            })
            edge2_diags = c2.wait_diagnostics(edge2_uri)
            assert edge2_diags == [], f"Core shadowing or pipe edge case failed: {edge2_diags}"

            # Plain alphanumeric #:prefix `s` rename: renaming `foo` -> `split` must NOT truncate to `plit`!
            pfx_a_path = os.path.join(mod_ren, "spfx_a.scm")
            pfx_b_path = os.path.join(mod_ren, "spfx_b.scm")
            pfx_a_uri = "file://" + pfx_a_path
            pfx_b_uri = "file://" + pfx_b_path
            pfx_a_src = "(define-module (ren spfx_a) #:export (foo))\n(define (foo x) x)\n"
            pfx_b_src = "(define-module (ren spfx_b) #:use-module ((ren spfx_a) #:prefix s))\n(define (g x) (sfoo x))\n"
            with open(pfx_a_path, "w", encoding="utf-8") as f:
                f.write(pfx_a_src)
            with open(pfx_b_path, "w", encoding="utf-8") as f:
                f.write(pfx_b_src)
            c2.notify("textDocument/didOpen", {"textDocument": {"uri": pfx_a_uri, "languageId": "guile", "version": 1, "text": pfx_a_src}})
            c2.wait_diagnostics(pfx_a_uri)
            c2.notify("textDocument/didOpen", {"textDocument": {"uri": pfx_b_uri, "languageId": "guile", "version": 1, "text": pfx_b_src}})
            c2.wait_diagnostics(pfx_b_uri)
            sren = c2.request("textDocument/rename", {
                "textDocument": {"uri": pfx_b_uri},
                "position": {"line": 1, "character": 16},
                "newName": "split",
            })
            assert sren and pfx_a_uri in sren["changes"] and pfx_b_uri in sren["changes"], f"Bad s-prefix rename: {sren}"
            assert all(e["newText"] == "split" for e in sren["changes"][pfx_a_uri]), f"Truncated alphanumeric prefix: {sren['changes'][pfx_a_uri]}"
            assert all(e["newText"] == "ssplit" for e in sren["changes"][pfx_b_uri]), f"Bad prefixed call rename: {sren['changes'][pfx_b_uri]}"

            # Invalid raw UTF-8 byte in frame body must return -32700 and keep wire synchronized for next request!
            bad_utf8_body = b'{"jsonrpc":"2.0","id":999,"x":"\xff"}'
            c2.proc.stdin.write(f"Content-Length: {len(bad_utf8_body)}\r\n\r\n".encode("ascii") + bad_utf8_body)
            c2.proc.stdin.flush()
            r_utf8 = c2.recv()
            assert r_utf8.get("error", {}).get("code") == -32700, f"Expected -32700 on invalid UTF-8 body: {r_utf8}"
            # Next valid request on same connection must still succeed!
            assert isinstance(c2.request("workspace/symbol", {"query": "foo-let"}), list)

            print("[PASS] 24. post-audit LSP fixes (OOB rangeFormat, #:select comp, half-open/non-overlap #;, when/parameterize, watchedFiles, alpha-prefix, UTF-8 framing)")

            c2.close()
        finally:
            if c2.proc.poll() is None:
                c2.proc.kill()

    print("\nALL 24 GUILE-LSP END-TO-END TESTS PASSED!")


if __name__ == "__main__":
    main()
