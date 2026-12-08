;; Review R106: lsp/guile-lsp/server.scm signature help, rename & bounds bugs
;; 1. compute-signature-help ignores local lexical functions (internal define /
;;    let-bound lambda / shadowed outer name) and extract-sig-params counts "."
;;    in "(f a b . rest)" as a separate parameter.
;; 2. compute-rename strips #:prefix prefixes on cross-file calls, clobbers
;;    #:select local aliases, and accepts invalid delimiter-containing new-name.
;; 3. word-prefix-at / word-at / in-module-import-context? crash on negative col,
;;    and extract-line-text ignores bare CR (\r) line endings.

(define *repo-root* (dirname (dirname (dirname (car (command-line))))))
(set! %load-path (cons (string-append *repo-root* "/lsp") %load-path))

(use-modules (guile-lsp json)
             (guile-lsp workspace)
             (guile-lsp server))

(define compute-signature-help (@@ (guile-lsp server) compute-signature-help))
(define extract-sig-params (@@ (guile-lsp server) extract-sig-params))
(define compute-rename (@@ (guile-lsp server) compute-rename))
(define word-prefix-at (@@ (guile-lsp server) word-prefix-at))
(define word-at (@@ (guile-lsp server) word-at))
(define in-module-import-context? (@@ (guile-lsp server) in-module-import-context?))
(define extract-line-text (@@ (guile-lsp server) extract-line-text))

;; 1a. Signature help for local lexical function & shadowed top-level function
(define ws1 (make-workspace))
(define src1
  (string-append
   "(define (outer a)\n"
   "  (define (inner x y . rest)\n"
   "    (+ x y))\n"
   "  (let ((outer (lambda (p q) (+ p q))))\n"
   "    (inner 1 2 3)\n"
   "    (outer 10 20)))\n"))
(define ana1 (ws-open-document! ws1 "file:///r106/local.scm" src1))

;; Cursor on 3rd arg `3` in `(inner 1 2 3)` (line 4, col 15)
(define sh-inner (compute-signature-help ws1 ana1 4 15))
(define sh-inner-label
  (if (eq? sh-inner 'null)
      #f
      (json-ref (cadr (json-ref sh-inner "signatures" '(arr))) "label" #f)))
(define sh-inner-active
  (if (eq? sh-inner 'null)
      #f
      (json-ref sh-inner "activeParameter" #f)))

;; Cursor on 2nd arg `20` in `(outer 10 20)` (line 5, col 14) -> shadowed local lambda
(define sh-shadow (compute-signature-help ws1 ana1 5 14))
(define sh-shadow-label
  (if (eq? sh-shadow 'null)
      #f
      (json-ref (cadr (json-ref sh-shadow "signatures" '(arr))) "label" #f)))

;; 1b. extract-sig-params with dotted rest parameter
(define sig-params (extract-sig-params "(inner x y . rest)"))

;; 2. Cross-file rename with #:prefix and #:select alias, plus invalid new-name
(define ws2 (make-workspace))
(define uri-mod "file:///r106/mod.scm")
(define uri-pfx "file:///r106/use_pfx.scm")
(define uri-als "file:///r106/use_alias.scm")

(define ana-mod
  (ws-open-document! ws2 uri-mod
    "(define-module (r106 mod) #:export (foo))\n(define (foo x) (+ x 1))\n"))
(ws-open-document! ws2 uri-pfx
  "(define-module (r106 use-pfx) #:use-module ((r106 mod) #:prefix m:))\n(define y (m:foo 42))\n")
(ws-open-document! ws2 uri-als
  "(define-module (r106 use-alias) #:use-module ((r106 mod) #:select ((foo . my-foo))))\n(define z (my-foo 42))\n")

;; Rename `foo` -> `bar` at `(define (foo x) ...)` (line 1, col 10)
(define ren (compute-rename ws2 ana-mod 1 10 "bar"))
(define ren-changes (if (eq? ren 'null) '(obj) (json-ref ren "changes" '(obj))))
(define (first-new-text uri)
  (let ((edits (json-ref ren-changes uri '(arr))))
    (if (and (pair? edits) (pair? (cdr edits)))
        (json-ref (cadr edits) "newText" #f)
        #f)))
(define ren-mod-text (first-new-text uri-mod))
(define ren-pfx-text (first-new-text uri-pfx))
;; In uri-als, `#:select ((foo . my-foo))` on line 0 updates `foo` -> `bar`,
;; while local alias `(my-foo 42)` on line 1 MUST remain untouched!
(define ren-als-edits
  (let ((edits (json-ref ren-changes uri-als '(arr))))
    (if (and (pair? edits) (pair? (cdr edits))) (cdr edits) '())))
(define ren-als-preserves-local-alias?
  (and (= (length ren-als-edits) 1)
       (= (json-ref-path-int (car ren-als-edits) '("range" "start" "line") -1) 0)
       (string=? (json-ref (car ren-als-edits) "newText" "") "bar")))

;; Invalid new-name should be rejected ('null)
(define ren-bad-space (compute-rename ws2 ana-mod 1 10 "bad name"))
(define ren-bad-paren (compute-rename ws2 ana-mod 1 10 "a)b"))
(define ren-bad-empty (compute-rename ws2 ana-mod 1 10 ""))

;; 3. Negative column safety & bare CR line extraction
(define neg-prefix
  (catch #t (lambda () (word-prefix-at "(abc def)" 0 -3)) (lambda (k . a) 'err)))
(define neg-word
  (catch #t (lambda () (word-at "(abc def)" 0 -3)) (lambda (k . a) 'err)))
(define neg-modctx
  (catch #t (lambda () (in-module-import-context? "(use-modules (a))" 0 -3)) (lambda (k . a) 'err)))
(define cr-lines
  (list (extract-line-text "line0\rline1\r\nline2\nline3" 0)
        (extract-line-text "line0\rline1\r\nline2\nline3" 1)
        (extract-line-text "line0\rline1\r\nline2\nline3" 2)
        (extract-line-text "line0\rline1\r\nline2\nline3" 3)))

(write (list (list sh-inner-label sh-inner-active sh-shadow-label sig-params)
             (list ren-mod-text ren-pfx-text ren-als-preserves-local-alias?
                   (eq? ren-bad-space 'null)
                   (eq? ren-bad-paren 'null)
                   (eq? ren-bad-empty 'null))
             (list neg-prefix neg-word neg-modctx cr-lines)))
(newline)
