;; Round 104: guile-lsp/parser.scm and guile-lsp/format.scm edge cases:
;; 1. parser.scm: datum-comment (#;) and quote/prefix tokens before ')' or ']'
;;    must not swallow the closing delimiter and cause cascading E0005/E0008 errors.
;; 2. format.scm: #! ... !# comments, #{...}# extended symbols, and |...| symbols
;;    containing unbalanced parens must not corrupt indentation of following forms.

(define *repo-root* (dirname (dirname (dirname (car (command-line))))))
(set! %load-path (cons (string-append *repo-root* "/lsp") %load-path))
(use-modules (guile-lsp parser)
             (guile-lsp format))

(define (diag-codes src)
  (map diag-code (parse-result-diagnostics (parse-guile-source src))))

;; 1. Parser recovery on #; and prefix tokens right before ')' / ']'
(define r-parse
  (list (diag-codes "(a #;)")
        (diag-codes "(list 1 ')")
        (diag-codes "[list 1 ,]")
        (length (parse-result-forms (parse-guile-source "(list 1 ')\n(define ok 2)")))))

;; 2. Formatter handling of #!...!#, #{...}#, and |...| with unbalanced parens
(define src-shebang "#!/usr/bin/env guile\n(unbalanced\n!#\n(define x 1)\n  (define y 2)")
(define src-brace "(define #{foo (bar}# 1)\n  (define z 2)")
(define src-pipe "(define |foo (bar| 1)\n  (define w 2)")

(define r-fmt
  (list (format-guile-source src-shebang)
        (format-guile-source src-brace)
        (format-guile-source src-pipe)))

(write (list r-parse r-fmt))
(newline)
