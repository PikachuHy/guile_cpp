# Guile Scheme Language Support (`guile-lsp`)

Full-featured GNU Guile Scheme language extension for VS Code, powered by the self-hosted **pure-Guile Language Server (LSP 3.17)** (`lsp/main.scm`) compatible with Guile 1.8 (`guile_cpp`), Guile 2.x, and Guile 3.x.

## Features

- **Diagnostics**: Unclosed/mismatched delimiters, unterminated strings & block comments, duplicate parameters/bindings (`W0001`), arity checking (`W0002`), and unbound variable detection (`W0003`) aware of Guile core, SRFIs, `ice-9`, and workspace modules.
- **Hover**: Signatures, export badges, module paths, procedure docstrings, preceding `;;` doc comments, and built-in Guile/R5RS reference docs.
- **Auto-Completion**: Lexically scoped locals, top-level definitions, cross-file imported symbols, Guile/R5RS built-ins, and module path completion inside `(use-modules ...)` / `#:use-module`.
- **Go to Definition**: Jump to local lexical bindings (`let`/`lambda`/`define`), top-level definitions, cross-file imported symbols, and jump directly to module source files from `(define-module ...)` / `(use-modules ...)`.
- **Find References & Document Highlight**: Lexically scoped and cross-file references with read/write highlighting.
- **Safe Rename (`F2`)**: Lexically aware single-file and multi-file rename with `prepareRename`.
- **Document Outline & Workspace Symbols**: Hierarchical `define` / internal `define` outline and fuzzy workspace-wide symbol search.
- **Signature Help**: Active signature and active parameter index while typing calls.
- **Formatting & Range Formatting**: Idiomatic Guile/Scheme indentation preserving comments and strings.
- **Folding Ranges & Semantic Tokens**: Multi-line S-expression & comment folding plus rich semantic highlighting.

## Runtime & Configuration

If no `guile` executable is detected on startup, the extension prompts to **automatically download a prebuilt `guile_cpp` runtime** (`macos-arm64` / `linux-x86_64`, SHA-256 verified) into VS Code's global storage, or lets you point to an existing Guile 1.8 / 2.x / 3.x installation. You can also run **`Guile LSP: Download guile_cpp Runtime`** from the Command Palette at any time.

- `guileLsp.guilePath`: Path to Guile binary (auto-detected from `GUILE_BIN`, managed downloaded `guile_cpp`, sibling `guile_cpp/build/guile`, or `PATH`).
- `guileLsp.serverPath`: Optional custom `guile-lsp` binary or `server/main.scm` (uses bundled server by default).
- `guileLsp.loadPaths`: Extra module search directories (`-L`).
- `guileLsp.downloadBaseUrl`: Optional custom mirror base URL for downloading `guile_cpp` release archives and `SHA256SUMS.txt`.
