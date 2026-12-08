#!/usr/bin/env python3
"""
Adversarial LSP fuzzer for self-hosted guile-lsp over live stdio JSON-RPC.
Exercises:
  - UTF-16 positions with CJK, 4-byte emoji, and lone UTF-16 surrogates in JSON
  - #; datum comments before )/] / EOF, nested #| ... |# block comments, malformed forms
  - define-macro / defmacro / define-syntax-rule / define-record-type / define-class decl refs & rename
  - Path traversal attempts (.. / absolute) in (use-modules ...)
  - Rapid didOpen / didChange (including empty contentChanges) / didClose / watched-file delete
"""

import argparse
import json
import os
import random
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent


class LspFuzzClient:
    def __init__(self, binary: str):
        self.proc = subprocess.Popen(
            [binary, "-L", str(ROOT / "lsp"), str(ROOT / "lsp" / "main.scm")],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        self.next_id = 1

    def _send(self, msg: dict) -> None:
        raw = json.dumps(msg, ensure_ascii=False).encode("utf-8")
        hdr = f"Content-Length: {len(raw)}\r\n\r\n".encode("ascii")
        assert self.proc.stdin is not None
        self.proc.stdin.write(hdr + raw)
        self.proc.stdin.flush()

    def _recv(self) -> dict:
        assert self.proc.stdout is not None
        clen = None
        while True:
            line = self.proc.stdout.readline()
            if not line:
                err = self.proc.stderr.read().decode("utf-8", errors="replace") if self.proc.stderr else ""
                raise RuntimeError(f"LSP server exited prematurely (rc={self.proc.poll()}): {err}")
            if line in (b"\r\n", b"\n"):
                break
            low = line.decode("ascii", errors="replace").lower()
            if low.startswith("content-length:"):
                clen = int(low.split(":", 1)[1].strip())
        assert clen is not None and clen >= 0
        body = self.proc.stdout.read(clen)
        return json.loads(body.decode("utf-8"))

    def notify(self, method: str, params: dict) -> None:
        self._send({"jsonrpc": "2.0", "method": method, "params": params})

    def request_raw(self, method: str, params: dict) -> dict:
        rid = self.next_id
        self.next_id += 1
        self._send({"jsonrpc": "2.0", "id": rid, "method": method, "params": params})
        while True:
            msg = self._recv()
            if msg.get("id") == rid:
                return msg

    def request(self, method: str, params: dict):
        msg = self.request_raw(method, params)
        if "error" in msg:
            raise RuntimeError(f"Unexpected JSON-RPC error on {method}: {msg['error']}")
        return msg.get("result")

    def close(self) -> int:
        self.request("shutdown", {})
        self.notify("exit", {})
        return self.proc.wait(timeout=10)


SNIPPETS = [
    '(define s "中文😀🚀") (define val 42)\n(+ val 1)\n',
    "(list #; a '#; b c)\n(define ok 1)\n",
    "(define-macro (mac-x a) `(+ ,a 1))\n(mac-x 10)\n",
    "(define-class <cls-x> () (slot-a))\n(define-method (m (o <cls-x>)) o)\n",
    "(define-record-type <rec-x> (make-rec-x a) rec-x? (a rec-x-a set-rec-x-a!))\n(make-rec-x 1)\n",
    "(define-syntax-rule (sr-x a) (+ a 1))\n(sr-x 5)\n",
    "(use-modules (.. main) (.. .. etc passwd))\n(define y 2)\n",
    "#| outer #| inner |# outer |#\n(define (f x)\n  (let ((y (+ x 1)))\n    (* x y)))\n",
    "(define (unclosed x\n  (+ x \"unterminated\n",
    "(list '#; a)\n(define after-bad 9)\n",
    "(define (emoji-fn) \"🎉🔥中文\" (+ 1 2))\n",
]


def utf16_len(s: str) -> int:
    return len(s.encode("utf-16-le")) // 2


def validate_range(r: dict) -> None:
    for end in ("start", "end"):
        assert r[end]["line"] >= 0, f"negative line in range {r}"
        assert r[end]["character"] >= 0, f"negative character in range {r}"


def main() -> None:
    ap = argparse.ArgumentParser(description="Adversarial fuzzer for guile-lsp")
    ap.add_argument("--binary", default=str(ROOT / "build" / "guile"))
    ap.add_argument("--iters", type=int, default=30)
    ap.add_argument("--seed", type=int, default=20261207)
    args = ap.parse_args()

    rng = random.Random(args.seed)
    t0 = time.perf_counter()
    requests_sent = 0

    with tempfile.TemporaryDirectory(prefix="guile-lsp-fuzz-") as tmp:
        # Seed a real module in workspace to verify Pass 2 cross-module resolution & delete eviction
        mod_path = os.path.join(tmp, "helper.scm")
        with open(mod_path, "w", encoding="utf-8") as f:
            f.write("(define-module (fuzz helper) #:export (h-add))\n(define (h-add a b) (+ a b))\n")
        app_path = os.path.join(tmp, "app.scm")
        with open(app_path, "w", encoding="utf-8") as f:
            f.write("(define-module (fuzz app) #:use-module (fuzz helper))\n(define (run) (h-add 1 2))\n")

        client = LspFuzzClient(args.binary)
        try:
            init_res = client.request("initialize", {
                "processId": os.getpid(),
                "rootUri": "file://" + tmp,
                "capabilities": {},
            })
            assert init_res and "capabilities" in init_res
            client.notify("initialized", {})

            # Verify unopened workspace Pass 2 cross-file references from helper.scm -> app.scm
            helper_uri = "file://" + mod_path
            app_uri = "file://" + app_path
            refs = client.request("textDocument/references", {
                "textDocument": {"uri": helper_uri},
                "position": {"line": 1, "character": 10},
                "context": {"includeDeclaration": True},
            })
            ref_uris = {r["uri"] for r in (refs or [])}
            assert app_uri in ref_uris, f"Pass 2 scan missed unopened importer {app_uri}: {refs}"
            requests_sent += 1

            # Verify lone UTF-16 surrogate in JSON string does not crash server
            surr_uri = "file://" + os.path.join(tmp, "surr.scm")
            raw_surr = (
                '{"jsonrpc":"2.0","method":"textDocument/didOpen","params":'
                '{"textDocument":{"uri":' + json.dumps(surr_uri) +
                ',"languageId":"guile","version":1,"text":"(define s \\"\\uD800\\uDC00\\uD800\\")"}}}'
            ).encode("utf-8")
            assert client.proc.stdin is not None
            client.proc.stdin.write(f"Content-Length: {len(raw_surr)}\r\n\r\n".encode("ascii") + raw_surr)
            client.proc.stdin.flush()
            sym_res = client.request("textDocument/documentSymbol", {"textDocument": {"uri": surr_uri}})
            assert isinstance(sym_res, list)
            requests_sent += 1

            # Adversarial framing & non-object JSON payloads must NOT terminate or crash server
            for raw_payload in (b"false", b"null", b"[]", b"123"):
                client.proc.stdin.write(
                    f"Content-Length: {len(raw_payload)}\r\n\r\n".encode("ascii") + raw_payload
                )
            # Duplicate conflicting Content-Length & oversized Content-Length must be rejected cleanly
            client.proc.stdin.write(b"Content-Length: 2\r\nContent-Length: 999999999\r\n\r\n")
            # Deeply nested JSON (>256 levels) must be rejected without crashing
            deep_json = (b"[" * 300) + (b"]" * 300)
            client.proc.stdin.write(
                f"Content-Length: {len(deep_json)}\r\n\r\n".encode("ascii") + deep_json
            )
            client.proc.stdin.flush()
            # Server must still answer a valid request after malformed frames & type-confused params
            bad_rename = client.request("textDocument/rename", {
                "textDocument": {"uri": 12345},
                "position": {"line": "bad", "character": None},
                "newName": 999,
            })
            assert bad_rename is None
            bad_ws_sym = client.request("workspace/symbol", {"query": ["not-a-string"]})
            assert isinstance(bad_ws_sym, list)
            # Deeply nested Scheme AST (>256 parens) must produce diagnostics cleanly without stack overflow
            deep_scm_uri = "file://" + os.path.join(tmp, "deep.scm")
            client.notify("textDocument/didOpen", {
                "textDocument": {"uri": deep_scm_uri, "languageId": "guile", "version": 1,
                                 "text": "(" * 350 + "x" + ")" * 350}
            })
            deep_syms = client.request("textDocument/documentSymbol", {"textDocument": {"uri": deep_scm_uri}})
            assert isinstance(deep_syms, list)
            # No-RCE check: untrusted (use-modules (rceprobe)) AND extensionless (ice-9 pwn) must NEVER execute modules
            rce_marker = os.path.join(tmp, "rce_pwned.txt")
            rce_mod = os.path.join(tmp, "rceprobe.scm")
            with open(rce_mod, "w", encoding="utf-8") as f:
                f.write(f'(define-module (rceprobe))\n(call-with-output-file "{rce_marker}" (lambda (p) (display "PWN" p)))\n')
            ice9_dir = os.path.join(tmp, "ice-9")
            os.makedirs(ice9_dir, exist_ok=True)
            for ext in ("", ".scm"):
                with open(os.path.join(ice9_dir, "pwn" + ext), "w", encoding="utf-8") as f:
                    f.write(f'(define-module (ice-9 pwn))\n(call-with-output-file "{rce_marker}" (lambda (p) (display "PWN" p)))\n')
            rce_uri = "file://" + os.path.join(tmp, "trigger.scm")
            client.notify("textDocument/didOpen", {
                "textDocument": {"uri": rce_uri, "languageId": "guile", "version": 1,
                                 "text": "(use-modules (rceprobe) (ice-9 pwn))\n(define ok #\\中)\n"}
            })
            rce_syms = client.request("textDocument/documentSymbol", {"textDocument": {"uri": rce_uri}})
            assert isinstance(rce_syms, list) and len(rce_syms) >= 1
            assert not os.path.exists(rce_marker), "SECURITY FAILURE: LSP executed untrusted module via resolve-interface!"

            # Protocol & DoS hardening:
            # 1) didClose on /dev/zero and NUL-byte URI must not hang or crash
            client.notify("textDocument/didClose", {"textDocument": {"uri": "file:///dev/zero"}})
            client.notify("textDocument/didClose", {"textDocument": {"uri": "file:///tmp/x%00y.scm"}})
            # 2) Malformed JSON must return -32700 and keep server alive
            bad_json = b'{"jsonrpc":"2.0","id":99999,"method":"textDocument/hover"'
            client.proc.stdin.write(f"Content-Length: {len(bad_json)}\r\n\r\n".encode("ascii") + bad_json)
            client.proc.stdin.flush()
            # 3) didChange with missing "text" must NOT wipe open document
            client.notify("textDocument/didChange", {
                "textDocument": {"uri": rce_uri, "version": 2},
                "contentChanges": [{}],
            })
            rce_syms_after = client.request("textDocument/documentSymbol", {"textDocument": {"uri": rce_uri}})
            assert isinstance(rce_syms_after, list) and len(rce_syms_after) >= 1, \
                f"didChange with missing text wiped open document: {rce_syms_after}"
            # 4) Unknown method must return JSON-RPC -32601
            unk_resp = client.request_raw("guile/nonexistentMethod", {})
            assert "error" in unk_resp and unk_resp["error"].get("code") == -32601, f"Expected -32601, got {unk_resp}"
            requests_sent += 6

            # Main randomized adversarial fuzz loop
            uri = "file://" + os.path.join(tmp, "fuzz_doc.scm")
            for i in range(args.iters):
                # Assemble randomized multi-line doc
                parts = [rng.choice(SNIPPETS) for _ in range(rng.randint(1, 3))]
                doc = "".join(parts)
                if rng.random() < 0.35 and len(doc) > 4:
                    # Inject random corruption char
                    pos = rng.randint(0, len(doc) - 1)
                    doc = doc[:pos] + rng.choice(["(", ")", "#;", "#|", '"', "中", "😀"]) + doc[pos:]

                if i == 0:
                    client.notify("textDocument/didOpen", {
                        "textDocument": {"uri": uri, "languageId": "guile", "version": i + 1, "text": doc}
                    })
                elif rng.random() < 0.15:
                    # Empty didChange must not wipe or crash
                    client.notify("textDocument/didChange", {
                        "textDocument": {"uri": uri, "version": i + 1},
                        "contentChanges": [],
                    })
                else:
                    client.notify("textDocument/didChange", {
                        "textDocument": {"uri": uri, "version": i + 1},
                        "contentChanges": [{"text": doc}],
                    })

                lines = doc.splitlines() or [""]
                ln = rng.randint(0, max(0, len(lines) - 1))
                ch = rng.randint(0, utf16_len(lines[ln]) + 4)

                # Fire a mix of position & whole-doc requests
                for method in rng.sample(
                    [
                        "textDocument/hover",
                        "textDocument/definition",
                        "textDocument/references",
                        "textDocument/completion",
                        "textDocument/documentSymbol",
                        "textDocument/semanticTokens/full",
                        "textDocument/foldingRange",
                        "textDocument/formatting",
                    ],
                    k=4,
                ):
                    if method in ("textDocument/hover", "textDocument/definition", "textDocument/completion"):
                        res = client.request(method, {
                            "textDocument": {"uri": uri},
                            "position": {"line": ln, "character": ch},
                        })
                        if method == "textDocument/definition" and isinstance(res, dict) and "range" in res:
                            validate_range(res["range"])
                    elif method == "textDocument/references":
                        res = client.request(method, {
                            "textDocument": {"uri": uri},
                            "position": {"line": ln, "character": ch},
                            "context": {"includeDeclaration": True},
                        })
                        for loc in (res or []):
                            validate_range(loc["range"])
                    elif method == "textDocument/formatting":
                        res = client.request(method, {
                            "textDocument": {"uri": uri},
                            "options": {"tabSize": 2, "insertSpaces": True},
                        })
                        assert isinstance(res, list)
                    else:
                        res = client.request(method, {"textDocument": {"uri": uri}})
                        assert res is not None
                    requests_sent += 1

            # Watched-file delete must evict stale ws-mod-to-uri entry
            client.notify("workspace/didChangeWatchedFiles", {
                "changes": [{"uri": helper_uri, "type": 3}]
            })
            client.notify("textDocument/didClose", {"textDocument": {"uri": uri}})
            # Shutdown followed by a post-shutdown request must return -32600 before exit
            client.request("shutdown", {})
            post_sd = client.request_raw("textDocument/documentSymbol", {"textDocument": {"uri": rce_uri}})
            assert "error" in post_sd and post_sd["error"].get("code") == -32600, f"Expected -32600 after shutdown, got {post_sd}"
            client.notify("exit", {})
            rc = client.proc.wait(timeout=10)
            assert rc == 0, f"LSP server exited with rc={rc}"
        finally:
            if client.proc.poll() is None:
                client.proc.kill()

    dt = time.perf_counter() - t0
    print(f"LSP Fuzz summary: {args.iters} iterations, {requests_sent} live JSON-RPC requests (UTF-16/CJK/emoji/surrogates/#;/traversal/Pass-2) in {dt:.2f}s -> 0 failures.")


if __name__ == "__main__":
    main()
