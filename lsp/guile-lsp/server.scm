;; ============================================================================
;; guile-lsp/server.scm — Guile Language Server (LSP 3.17 / JSON-RPC 2.0)
;;
;; Capabilities:
;;   - Diagnostics (syntax errors, duplicate bindings, arity checks, unbound vars)
;;   - Hover (local/top-level/imported signatures, docstrings, Guile builtins)
;;   - Completion (in-scope locals, top-level, imported, builtins, module names)
;;   - Go-to-Definition (lexical bindings, top-level, cross-file & module paths)
;;   - Find References (lexically scoped + cross-file for exported/top-level)
;;   - Prepare Rename & Rename (lexically safe single/multi-file rename)
;;   - Document Symbol (hierarchical outline with internal defines)
;;   - Workspace Symbol (fuzzy search across all indexed Scheme files)
;;   - Signature Help (active call signature & active parameter tracking)
;;   - Document Highlight (read/write occurrences in lexical scope)
;;   - Formatting & Range Formatting (idiomatic Guile indentation)
;;   - Folding Range (multi-line S-expressions & comment blocks)
;;   - Semantic Tokens (full)
;; ============================================================================

(define-module (guile-lsp server)
  #:use-module (srfi srfi-1)
  #:use-module (srfi srfi-13)
  #:use-module (ice-9 format)
  #:use-module (guile-lsp compat)
  #:use-module (guile-lsp json)
  #:use-module (guile-lsp parser)
  #:use-module (guile-lsp builtins)
  #:use-module (guile-lsp analyzer)
  #:use-module (guile-lsp workspace)
  #:use-module (guile-lsp format)
  #:export (run-guile-lsp
            *lsp-version*))

(define *lsp-version* "0.1.0")
(define *log-port* #f)

(define (lsp-log fmt . args)
  (catch #t
    (lambda ()
      (let ((p (or *log-port* (current-error-port))))
        (display "[guile-lsp] " p)
        (apply format p fmt args)
        (newline p)
        (force-output p)))
    (lambda _ #f)))

;; ============================================================================
;; LSP JSON Builders
;; ============================================================================

(define (lsp-pos line col)
  `(obj ("line" . ,line) ("character" . ,col)))

(define (lsp-range sl sc el ec)
  `(obj ("start" . ,(lsp-pos sl sc))
        ("end" . ,(lsp-pos el ec))))

(define (lsp-location uri sl sc el ec)
  `(obj ("uri" . ,uri)
        ("range" . ,(lsp-range sl sc el ec))))

(define (binding-kind->lsp-sym-kind k)
  (cond
    ((eq? k 'module) 2)
    ((eq? k 'class) 5)
    ((eq? k 'function) 12)
    ((eq? k 'macro) 12)
    ((eq? k 'record) 23)
    ((eq? k 'parameter) 13)
    (else 13)))

(define (binding-kind->lsp-comp-kind k)
  (cond
    ((eq? k 'keyword) 14)
    ((eq? k 'macro) 14)
    ((eq? k 'function) 3)
    ((eq? k 'class) 7)
    ((eq? k 'record) 22)
    ((eq? k 'module) 9)
    ((eq? k 'parameter) 6)
    (else 6)))

(define (diag->json d)
  `(obj ("range" . ,(lsp-range (diag-sl d) (diag-sc d) (diag-el d) (diag-ec d)))
        ("severity" . ,(diag-severity d))
        ("code" . ,(diag-code d))
        ("source" . "guile-lsp")
        ("message" . ,(diag-message d))))

(define (publish-diagnostics! uri diags)
  (send-notification
   "textDocument/publishDiagnostics"
   `(obj ("uri" . ,uri)
         ("diagnostics" . (arr ,@(map diag->json diags))))))

;; ============================================================================
;; Position Lookup Helpers
;; ============================================================================

(define (find-ref-at analysis line col)
  (let loop ((xs (analysis-references analysis)))
    (if (null? xs)
        #f
        (let ((r (car xs)))
          (if (pos-in-range? line col (ref-sl r) (ref-sc r) (ref-el r) (ref-ec r))
              r
              (loop (cdr xs)))))))

(define (find-import-at analysis line col)
  (let loop ((xs (analysis-imports analysis)))
    (if (null? xs)
        #f
        (let ((im (car xs)))
          (if (pos-in-range? line col (import-sl im) (import-sc im) (import-el im) (import-ec im))
              im
              (loop (cdr xs)))))))

    ;; Split source into a vector of line strings in a single O(N) pass
(define (split-lines-vec source)
  (let ((n (string-length source))
        (lines '()))
    (let loop ((i 0) (start 0))
      (cond
        ((>= i n)
         (list->vector (reverse (cons (substring source start n) lines))))
        ((char=? (string-ref source i) #\newline)
         (set! lines (cons (substring source start i) lines))
         (loop (+ i 1) (+ i 1)))
        ((char=? (string-ref source i) #\return)
         (let ((line-str (substring source start i)))
           (set! lines (cons line-str lines))
           (if (and (< (+ i 1) n) (char=? (string-ref source (+ i 1)) #\newline))
               (loop (+ i 2) (+ i 2))
               (loop (+ i 1) (+ i 1)))))
        (else (loop (+ i 1) start))))))

(define (line-vec-ref lvec idx)
  (if (and (>= idx 0) (< idx (vector-length lvec)))
      (vector-ref lvec idx)
      ""))

;; Extract identifier prefix immediately before (line, col) in raw source text
(define (extract-line-text source target-line)
  (if (< target-line 0)
      ""
      (let ((n (string-length source)))
        (let loop ((i 0) (ln 0))
          (cond
            ((= ln target-line)
             (let end-loop ((j i))
               (if (or (>= j n)
                       (char=? (string-ref source j) #\newline)
                       (char=? (string-ref source j) #\return))
                   (substring source i j)
                   (end-loop (+ j 1)))))
            ((>= i n) "")
            ((char=? (string-ref source i) #\newline)
             (loop (+ i 1) (+ ln 1)))
            ((char=? (string-ref source i) #\return)
             (if (and (< (+ i 1) n) (char=? (string-ref source (+ i 1)) #\newline))
                 (loop (+ i 2) (+ ln 1))
                 (loop (+ i 1) (+ ln 1))))
            (else
             (loop (+ i 1) ln)))))))

(define (word-prefix-at source line col)
  (let* ((ltxt (extract-line-text source line))
         (c (utf16-col->string-index ltxt col)))
    (let loop ((i (- c 1)))
      (if (or (< i 0) (delimiter-char? (string-ref ltxt i)))
          (substring ltxt (+ i 1) c)
          (loop (- i 1))))))

(define (word-at source line col)
  (let* ((ltxt (extract-line-text source line))
         (n (string-length ltxt))
         (c (utf16-col->string-index ltxt col)))
    (let ((start (let loop ((i (- c 1)))
                   (if (or (< i 0) (delimiter-char? (string-ref ltxt i)))
                       (+ i 1)
                       (loop (- i 1)))))
          (end (let loop ((i c))
                 (if (or (>= i n) (delimiter-char? (string-ref ltxt i)))
                     i
                     (loop (+ i 1))))))
      (if (< start end)
          (list (substring ltxt start end)
                (string-index->utf16-col ltxt start)
                (string-index->utf16-col ltxt end))
          #f))))

;; Extract multi-line / multi-segment module import context before (line, col).
;; Returns (list mod-prefix open-line open-col) if cursor is inside a module path
;; in `(use-modules (...))`, `(use-syntax (...))`, `#:use-module (...)`,
;; `#:use-syntax (...)`, or `#:autoload (...)`, else #f.
(define (line-col->offset source target-line target-col)
  (let ((n (string-length source)))
    (let loop ((i 0) (ln 0))
      (cond
        ((= ln target-line)
         (let end-loop ((j i))
           (if (or (>= j n)
                   (char=? (string-ref source j) #\newline)
                   (char=? (string-ref source j) #\return))
               (+ i (utf16-col->string-index (substring source i j) target-col))
               (end-loop (+ j 1)))))
        ((>= i n) n)
        ((char=? (string-ref source i) #\newline) (loop (+ i 1) (+ ln 1)))
        ((char=? (string-ref source i) #\return)
         (if (and (< (+ i 1) n) (char=? (string-ref source (+ i 1)) #\newline))
             (loop (+ i 2) (+ ln 1))
             (loop (+ i 1) (+ ln 1))))
        (else (loop (+ i 1) ln))))))

(define (offset->line-col source off)
  (let ((limit (min off (string-length source))))
    (let loop ((i 0) (ln 0) (ls 0))
      (cond
        ((>= i limit)
         (cons ln (string-index->utf16-col (substring source ls limit) (- limit ls))))
        ((char=? (string-ref source i) #\newline)
         (loop (+ i 1) (+ ln 1) (+ i 1)))
        ((char=? (string-ref source i) #\return)
         (if (and (< (+ i 1) limit) (char=? (string-ref source (+ i 1)) #\newline))
             (loop (+ i 2) (+ ln 1) (+ i 2))
             (loop (+ i 1) (+ ln 1) (+ i 1))))
        (else (loop (+ i 1) ln ls))))))

(define (module-import-completion-ctx source line col)
  (let* ((cursor (line-col->offset source line col))
         (scan-limit (max 0 (- cursor 2048))))
    ;; Find innermost unclosed '(' before cursor (skipping balanced sibling parens)
    (define (find-enclosing-open pos)
      (let loop ((i (- pos 1)) (depth 0))
        (cond
          ((< i scan-limit) #f)
          ((char=? (string-ref source i) #\))
           (loop (- i 1) (+ depth 1)))
          ((char=? (string-ref source i) #\()
           (if (= depth 0) i (loop (- i 1) (- depth 1))))
          (else (loop (- i 1) depth)))))
    (define (read-prev-token pos)
      (let skip-ws ((i (- pos 1)))
        (cond
          ((< i scan-limit) #f)
          ((char-whitespace? (string-ref source i)) (skip-ws (- i 1)))
          (else
           (let scan ((j i))
             (if (or (< j scan-limit) (delimiter-char? (string-ref source j)))
                 (substring source (+ j 1) (+ i 1))
                 (scan (- j 1))))))))
    (define (read-head-after-open open-pos)
      (let ((n (string-length source)))
        (let skip-ws ((i (+ open-pos 1)))
          (cond
            ((>= i n) #f)
            ((char-whitespace? (string-ref source i)) (skip-ws (+ i 1)))
            (else
             (let scan ((j i))
               (if (or (>= j n) (delimiter-char? (string-ref source j)))
                   (substring source i j)
                   (scan (+ j 1)))))))))
    (define (first-subform-in? outer-open inner-open)
      (let loop ((i (+ outer-open 1)))
        (cond
          ((>= i inner-open) #t)
          ((char-whitespace? (string-ref source i)) (loop (+ i 1)))
          (else #f))))
    (let ((inner-open (find-enclosing-open cursor)))
      (if (not inner-open)
          #f
          (let* ((prev-tok (read-prev-token inner-open))
                 (outer-open (find-enclosing-open inner-open))
                 (outer-head (and outer-open (read-head-after-open outer-open)))
                 (outer-prev (and outer-open (read-prev-token outer-open)))
                 (grand-open (and outer-open (find-enclosing-open outer-open)))
                 (grand-head (and grand-open (read-head-after-open grand-open)))
                 (first-in-outer? (and outer-open (first-subform-in? outer-open inner-open)))
                 (is-mod-ctx?
                  (or (and prev-tok (or (string=? prev-tok "#:use-module")
                                        (string=? prev-tok ":use-module")
                                        (string=? prev-tok "#:use-syntax")
                                        (string=? prev-tok ":use-syntax")
                                        (string=? prev-tok "#:autoload")
                                        (string=? prev-tok ":autoload")))
                      (and outer-head (or (string=? outer-head "use-modules")
                                          (string=? outer-head "use-syntax")))
                      ;; Extended spec: ((mod path) #:prefix ...) — only the first subform is the module path!
                      (and first-in-outer? outer-prev
                           (or (string=? outer-prev "#:use-module")
                               (string=? outer-prev ":use-module")
                               (string=? outer-prev "#:use-syntax")
                               (string=? outer-prev ":use-syntax")))
                      (and first-in-outer? grand-head
                           (or (string=? grand-head "use-modules")
                               (string=? grand-head "use-syntax"))))))
            (if (not is-mod-ctx?)
                #f
                (let* ((start-off (+ inner-open 1))
                       (raw (substring source start-off cursor))
                       (lc (offset->line-col source start-off)))
                  ;; Reject if raw contains quotes/comments/keywords
                  (if (or (string-index raw #\") (string-index raw #\;) (string-index raw #\#))
                      #f
                      (list (string-trim raw) (car lc) (cdr lc))))))))))

(define (in-module-import-context? source line col)
  (and (module-import-completion-ctx source line col) #t))

;; ============================================================================
;; Hover
;; ============================================================================

(define (format-binding-hover b mod-name-str)
  (let ((kind-label (symbol->string (binding-kind b)))
        (sig (binding-signature b))
        (doc (binding-doc b))
        (exp? (binding-exported? b)))
    (string-append
     "```scheme\n" sig "\n```\n"
     "*" kind-label "*"
     (if exp? " · **exported**" "")
     (if mod-name-str (string-append " · module `" mod-name-str "`") "")
     (if (and doc (> (string-length doc) 0))
         (string-append "\n\n---\n" doc)
         ""))))

(define (compute-hover ws analysis line col)
  (let ((im (find-import-at analysis line col)))
    (if im
        (let* ((parts (import-mod-parts im))
               (mstr (format-module-name parts))
               (uri (ws-resolve-module-uri ws parts))
               (md (string-append "```scheme\n" mstr "\n```\nGuile module"
                                  (if uri (string-append "\n\n`" (uri->path uri) "`") ""))))
          `(obj ("contents" . (obj ("kind" . "markdown") ("value" . ,md)))
                ("range" . ,(lsp-range (import-sl im) (import-sc im)
                                       (import-el im) (import-ec im)))))
        (let ((ref (find-ref-at analysis line col)))
          (if (not ref)
              'null
              (let* ((tid (ref-target-id ref))
                     (nm (ref-name ref))
                     (rng (lsp-range (ref-sl ref) (ref-sc ref) (ref-el ref) (ref-ec ref))))
                (cond
                  ((integer? tid)
                   (let ((b (hashv-ref (analysis-binding-by-id analysis) tid #f)))
                     (if b
                         `(obj ("contents" .
                                (obj ("kind" . "markdown")
                                     ("value" . ,(format-binding-hover
                                                  b
                                                  (and (binding-top? b)
                                                       (analysis-module-name analysis)
                                                       (format-module-name (analysis-module-name analysis)))))))
                               ("range" . ,rng))
                         'null)))
                  ((and (pair? tid) (eq? (car tid) 'imported))
                   (let* ((mod-parts (cadr tid))
                          (orig-name (cddr tid))
                          (found (ws-lookup-module-binding ws mod-parts orig-name)))
                     (if found
                         `(obj ("contents" .
                                (obj ("kind" . "markdown")
                                     ("value" . ,(format-binding-hover
                                                  (cdr found)
                                                  (format-module-name mod-parts)))))
                               ("range" . ,rng))
                         (let ((bi (lookup-builtin orig-name)))
                           (if bi
                               `(obj ("contents" .
                                      (obj ("kind" . "markdown")
                                           ("value" . ,(string-append
                                                        "```scheme\n" (builtin-signature bi) "\n```\n"
                                                        "*" (symbol->string (builtin-kind bi)) "* · module `"
                                                        (format-module-name mod-parts) "`\n\n"
                                                        (builtin-doc bi)))))
                                     ("range" . ,rng))
                               `(obj ("contents" .
                                      (obj ("kind" . "markdown")
                                           ("value" . ,(string-append
                                                        "```scheme\n" orig-name "\n```\nImported from `"
                                                        (format-module-name mod-parts) "`"))))
                                     ("range" . ,rng)))))))
                  (else
                   (let ((bi (lookup-builtin nm)))
                     (if bi
                         `(obj ("contents" .
                                (obj ("kind" . "markdown")
                                     ("value" . ,(string-append
                                                  "```scheme\n" (builtin-signature bi) "\n```\n"
                                                  "*" (symbol->string (builtin-kind bi)) "* · Guile built-in\n\n"
                                                  (builtin-doc bi)))))
                               ("range" . ,rng))
                         'null))))))))))

;; ============================================================================
;; Completion
;; ============================================================================

(define (make-comp-item label kind detail doc)
  `(obj ("label" . ,label)
        ("kind" . ,kind)
        ("detail" . ,(or detail ""))
        ,@(if (and doc (> (string-length doc) 0))
              `(("documentation" . (obj ("kind" . "markdown") ("value" . ,doc))))
              '())))

(define (make-comp-item-with-edit label kind detail doc edit-range new-text)
  `(obj ("label" . ,label)
        ("kind" . ,kind)
        ("detail" . ,(or detail ""))
        ("textEdit" . (obj ("range" . ,edit-range) ("newText" . ,new-text)))
        ,@(if (and doc (> (string-length doc) 0))
              `(("documentation" . (obj ("kind" . "markdown") ("value" . ,doc))))
              '())))

(define (compute-completion ws analysis line col)
  (let* ((src (analysis-source analysis))
         (prefix (word-prefix-at src line col))
         (mod-ctx (module-import-completion-ctx src line col))
         (seen (make-hash-table 256))
         (items '()))

    (define (add-item! label kind detail doc)
      (when (and (not (hash-ref seen label #f))
                 (or (= (string-length prefix) 0)
                     (string-prefix-ci? prefix label)))
        (hash-set! seen label #t)
        (set! items (cons (make-comp-item label kind detail doc) items))))

    ;; Module path completions when typing inside (use-modules (...)) / #:use-module (...)
    (when mod-ctx
      (let* ((mpfx (list-ref mod-ctx 0))
             (oln  (list-ref mod-ctx 1))
             (ocol (list-ref mod-ctx 2))
             ;; LSP 3.17 requires CompletionItem.textEdit.range to be single-line
             (single-line? (= oln line))
             (erng (and single-line? (lsp-range oln ocol line col))))
        (for-each
         (lambda (mkey)
           (when (and (not (hash-ref seen mkey #f))
                      (or (= (string-length mpfx) 0)
                          (string-prefix-ci? mpfx mkey)))
             (hash-set! seen mkey #t)
             (set! items
                   (cons (if erng
                             (make-comp-item-with-edit
                              mkey 9 (string-append "module (" mkey ")") "Guile module" erng mkey)
                             (make-comp-item
                              mkey 9 (string-append "module (" mkey ")") "Guile module"))
                         items))))
         (ws-all-module-names ws))))

    ;; 1. Local lexical bindings in scope (from nearest reference or all bindings whose form spans cursor)
    (let ((ref (find-ref-at analysis line col)))
      (when ref
        (for-each
         (lambda (kv)
           (let ((b (hashv-ref (analysis-binding-by-id analysis) (cdr kv) #f)))
             (when b
               (add-item! (binding-name b)
                          (binding-kind->lsp-comp-kind (binding-kind b))
                          (binding-signature b)
                          (binding-doc b)))))
         (ref-scope-env ref))))

    ;; Also include any lexical binding whose enclosing form contains cursor
    (for-each
     (lambda (b)
       (when (or (binding-top? b)
                 (pos-in-range? line col
                                (binding-fsl b) (binding-fsc b)
                                (binding-fel b) (binding-fec b)))
         (add-item! (binding-name b)
                    (binding-kind->lsp-comp-kind (binding-kind b))
                    (binding-signature b)
                    (binding-doc b))))
     (analysis-bindings analysis))

    ;; 2. Imported module symbols (filter by prefix BEFORE workspace lookup to avoid I/O storms)
    (hash-for-each
     (lambda (local-name imp)
       (when (and (not (hash-ref seen local-name #f))
                  (or (= (string-length prefix) 0)
                      (string-prefix-ci? prefix local-name)))
         (let* ((mod-parts (car imp))
                (orig-name (cdr imp))
                (found (ws-lookup-module-binding ws mod-parts orig-name)))
           (if found
               (let ((b (cdr found)))
                 (add-item! local-name
                            (binding-kind->lsp-comp-kind (binding-kind b))
                            (string-append (binding-signature b) "  [" (format-module-name mod-parts) "]")
                            (binding-doc b)))
               (add-item! local-name 3 (string-append "from " (format-module-name mod-parts)) #f)))))
     (analysis-imported-syms analysis))

    ;; 3. Curated Guile & R5RS builtins
    (for-each
     (lambda (bi)
       (add-item! (builtin-name bi)
                  (binding-kind->lsp-comp-kind (builtin-kind bi))
                  (builtin-signature bi)
                  (builtin-doc bi)))
     (all-builtin-entries))

    `(arr ,@(reverse items))))

;; ============================================================================
;; Go-to-Definition
;; ============================================================================

(define (compute-definition ws analysis line col)
  (let ((im (find-import-at analysis line col)))
    (if im
        (let ((target-uri (ws-resolve-module-uri ws (import-mod-parts im))))
          (if target-uri
              (lsp-location target-uri 0 0 0 0)
              'null))
        (let ((ref (find-ref-at analysis line col)))
          (if (not ref)
              'null
              (let ((tid (ref-target-id ref)))
                (cond
                  ((integer? tid)
                   (let ((b (hashv-ref (analysis-binding-by-id analysis) tid #f)))
                     (if b
                         (lsp-location (analysis-uri analysis)
                                       (binding-sl b) (binding-sc b)
                                       (binding-el b) (binding-ec b))
                         'null)))
                  ((and (pair? tid) (eq? (car tid) 'imported))
                   (let* ((mod-parts (cadr tid))
                          (orig-name (cddr tid))
                          (found (ws-lookup-module-binding ws mod-parts orig-name)))
                     (cond
                       (found
                        (let ((turi (car found))
                              (b (cdr found)))
                          (lsp-location turi
                                        (binding-sl b) (binding-sc b)
                                        (binding-el b) (binding-ec b))))
                       ((ws-lookup-builtin-location ws orig-name)
                        => (lambda (loc)
                             (lsp-location (list-ref loc 0)
                                           (list-ref loc 1) (list-ref loc 2)
                                           (list-ref loc 1) (list-ref loc 3))))
                       ((ws-resolve-module-uri ws mod-parts)
                        => (lambda (muri)
                             (lsp-location muri 0 0 0 0)))
                       (else 'null))))
                  (else
                   (let ((bloc (ws-lookup-builtin-location ws (ref-name ref))))
                     (if bloc
                         (lsp-location (list-ref bloc 0)
                                       (list-ref bloc 1) (list-ref bloc 2)
                                       (list-ref bloc 1) (list-ref bloc 3))
                         'null))))))))))

;; ============================================================================
;; Find References & Document Highlight
;; ============================================================================

(define (resolve-target-canonical ws analysis line col)
  ;; Returns (list 'local uri binding) or (list 'exported def-mod-parts def-orig-name target-uri binding) or #f
  (let ((ref (find-ref-at analysis line col)))
    (if (not ref)
        #f
        (let ((tid (ref-target-id ref)))
          (cond
            ((integer? tid)
             (let ((b (hashv-ref (analysis-binding-by-id analysis) tid #f)))
               (if b
                   (if (and (binding-top? b) (analysis-module-name analysis))
                       (list 'exported (analysis-module-name analysis) (binding-name b)
                             (analysis-uri analysis) b)
                       (list 'local (analysis-uri analysis) b))
                   #f)))
            ((and (pair? tid) (eq? (car tid) 'imported))
             (let* ((mod-parts (cadr tid))
                    (orig-name (cddr tid))
                    (found (ws-lookup-module-binding ws mod-parts orig-name)))
               (if found
                   (let* ((def-uri (car found))
                          (def-b   (cdr found))
                          (def-ana (ws-get-analysis ws def-uri))
                          (def-mod (or (and def-ana (analysis-module-name def-ana)) mod-parts)))
                     (list 'exported def-mod (binding-name def-b) def-uri def-b))
                   #f)))
            (else #f))))))

(define (same-mod? a b)
  (and (list? a) (list? b) (equal? a b)))

(define (collect-references-for-target ws target include-decl? only-uri-opt)
  (let ((kind (car target))
        (locs '()))
    (cond
      ((eq? kind 'local)
       (let* ((uri (list-ref target 1))
              (b (list-ref target 2))
              (bid (binding-id b))
              (ana (and (or (not only-uri-opt) (string=? uri only-uri-opt))
                        (ws-get-analysis ws uri))))
         (when ana
           (for-each
            (lambda (r)
              (when (equal? (ref-target-id r) bid)
                (let ((is-decl? (and (= (ref-sl r) (binding-sl b))
                                     (= (ref-sc r) (binding-sc b)))))
                  (when (or include-decl? (not is-decl?))
                    (set! locs (cons (list uri (ref-sl r) (ref-sc r) (ref-el r) (ref-ec r)
                                           is-decl? (ref-name r) (ref-target-id r))
                                     locs))))))
            (analysis-references ana)))))
      ((eq? kind 'exported)
       (let ((mod-parts (list-ref target 1))
             (orig-name (list-ref target 2))
             (def-uri   (list-ref target 3))
             (def-b     (list-ref target 4))
             (imp-cache (make-hash-table 32))
             ;; Snapshot docs first (and only scan cur-uri for documentHighlight) so ws-all-docs is
             ;; never mutated during iteration and stdlib files are never pulled in on cursor move.
             (doc-entries
              (if only-uri-opt
                  (let ((a (ws-get-analysis ws only-uri-opt)))
                    (if a (list (cons only-uri-opt a)) '()))
                  (hash-fold (lambda (u a acc) (cons (cons u a) acc)) '() (ws-all-docs ws)))))
         (define (import-matches-target? ref-mod ref-orig)
           (or (and (same-mod? ref-mod mod-parts) (string=? ref-orig orig-name))
               (let* ((key (cons ref-mod ref-orig))
                      (cached (hash-ref imp-cache key 'miss)))
                 (if (not (eq? cached 'miss))
                     cached
                     (let* ((f (ws-lookup-indexed-module-binding ws ref-mod ref-orig))
                            (ok (and f
                                     (string=? (car f) def-uri)
                                     (= (binding-id (cdr f)) (binding-id def-b)))))
                       (hash-set! imp-cache key ok)
                       ok)))))
         (for-each
          (lambda (entry)
            (let ((uri (car entry))
                  (ana (cdr entry)))
              (for-each
               (lambda (r)
                 (let ((tid (ref-target-id r)))
                   (cond
                     ((and (string=? uri def-uri) (equal? tid (binding-id def-b)))
                      (let ((is-decl? (and (= (ref-sl r) (binding-sl def-b))
                                           (= (ref-sc r) (binding-sc def-b)))))
                        (when (or include-decl? (not is-decl?))
                          (set! locs (cons (list uri (ref-sl r) (ref-sc r) (ref-el r) (ref-ec r)
                                                 is-decl? (ref-name r) tid)
                                           locs)))))
                     ((and (pair? tid) (eq? (car tid) 'imported)
                           (import-matches-target? (cadr tid) (cddr tid)))
                      (set! locs (cons (list uri (ref-sl r) (ref-sc r) (ref-el r) (ref-ec r)
                                             #f (ref-name r) tid)
                                       locs))))))
               (analysis-references ana))))
          doc-entries))))
    (reverse locs)))

(define (compute-references ws analysis line col include-decl?)
  (let ((target (resolve-target-canonical ws analysis line col)))
    (if (not target)
        '(arr)
        `(arr ,@(map (lambda (loc)
                       (lsp-location (list-ref loc 0)
                                     (list-ref loc 1) (list-ref loc 2)
                                     (list-ref loc 3) (list-ref loc 4)))
                     (collect-references-for-target ws target include-decl? #f))))))

(define (compute-document-highlight ws analysis line col)
  (let ((target (resolve-target-canonical ws analysis line col))
        (cur-uri (analysis-uri analysis)))
    (if (not target)
        '(arr)
        (let ((locs (collect-references-for-target ws target #t cur-uri)))
          `(arr ,@(map (lambda (loc)
                         `(obj ("range" . ,(lsp-range (list-ref loc 1) (list-ref loc 2)
                                                      (list-ref loc 3) (list-ref loc 4)))
                               ("kind" . ,(if (list-ref loc 5) 3 2))))
                       locs))))))

;; ============================================================================
;; Prepare Rename & Rename
;; ============================================================================

;; Determine how an imported reference `rname` with target `tid` maps to canonical `orig-name`:
;; Returns "" if unprefixed exact match, prefix string if `#:prefix` match, or #f if `#:select` alias.
(define (find-import-prefix-for-ref ana ref-tid rname orig-name)
  (cond
    ((string=? rname orig-name) "")
    ((and ana (pair? ref-tid) (eq? (car ref-tid) 'imported))
     (let ((ref-mod (cadr ref-tid))
           (ref-orig (cddr ref-tid)))
       (if (not (string=? ref-orig orig-name))
           #f
           (let loop ((ims (analysis-imports ana)))
             (if (null? ims)
                 #f
                 (let* ((im (car ims))
                        (pfx (import-prefix im)))
                   (if (and (same-mod? (import-mod-parts im) ref-mod)
                            (string? pfx)
                            (> (string-length pfx) 0)
                            (string=? rname (string-append pfx orig-name)))
                       pfx
                       (loop (cdr ims)))))))))
    (else #f)))

(define (compute-prepare-rename ws analysis line col)
  (let ((ref (find-ref-at analysis line col))
        (target (resolve-target-canonical ws analysis line col)))
    (cond
      ((or (not ref) (not target)) 'null)
      ((eq? (car target) 'local)
       `(obj ("range" . ,(lsp-range (ref-sl ref) (ref-sc ref) (ref-el ref) (ref-ec ref)))
             ("placeholder" . ,(ref-name ref))))
      (else
       (let* ((orig-name (list-ref target 2))
              (pfx (find-import-prefix-for-ref analysis (ref-target-id ref) (ref-name ref) orig-name)))
         (if (not pfx)
             ;; Refuse renaming through a #:select alias or export alias
             'null
             (let ((pfx-u16 (string-index->utf16-col pfx (string-length pfx))))
               `(obj ("range" . ,(lsp-range (ref-sl ref) (+ (ref-sc ref) pfx-u16)
                                            (ref-el ref) (ref-ec ref)))
                     ("placeholder" . ,orig-name)))))))))

(define (valid-scheme-identifier? s)
  (and (string? s)
       (> (string-length s) 0)
       (not (string=? s "."))
       (not (char=? (string-ref s 0) #\#))
       (not (catch #t (lambda () (string->number s)) (lambda _ #t)))
       (let ((n (string-length s)))
         (let loop ((i 0))
           (cond
             ((>= i n) #t)
             ((let ((c (string-ref s i)))
                (or (delimiter-char? c)
                    (< (char->integer c) 32)
                    (= (char->integer c) 127)))
              #f)
             (else (loop (+ i 1))))))))

(define (rename-text-for-loc ws target loc new-name)
  (if (eq? (car target) 'local)
      new-name
      (let* ((orig-name (list-ref target 2))
             (u (list-ref loc 0))
             (rname (list-ref loc 6))
             (rtid  (list-ref loc 7))
             (ana (ws-get-analysis ws u))
             (pfx (find-import-prefix-for-ref ana rtid rname orig-name)))
        (if pfx
            (string-append pfx new-name)
            #f))))

(define (delimited-prefix? pfx)
  (let ((n (string-length pfx)))
    (and (> n 0)
         (let ((last-c (string-ref pfx (- n 1))))
           (or (char=? last-c #\:) (char=? last-c #\/)
               (char=? last-c #\-) (char=? last-c #\.))))))

(define (compute-rename ws analysis line col new-name)
  (let ((ref (find-ref-at analysis line col))
        (target (resolve-target-canonical ws analysis line col)))
    (if (or (not ref) (not target))
        'null
        (let* ((canonical-new
                (if (eq? (car target) 'local)
                    new-name
                    (let* ((orig-name (list-ref target 2))
                           (pfx (find-import-prefix-for-ref analysis (ref-target-id ref) (ref-name ref) orig-name)))
                      (cond
                        ((not pfx) #f)
                        ;; Only auto-strip namespace-delimited prefixes (e.g. `p:` in `p:bar`) when a
                        ;; client skips prepareRename; never truncate plain alphanumeric prefixes like `s` in `split`.
                        ((and (delimited-prefix? pfx)
                              (string-prefix? pfx new-name)
                              (> (string-length new-name) (string-length pfx)))
                         (substring new-name (string-length pfx)))
                        (else new-name))))))
          (if (not (and canonical-new (valid-scheme-identifier? canonical-new)))
              'null
              (let ((locs (collect-references-for-target ws target #t #f))
                    (seen-spans (make-hash-table 32))
                    (by-uri (make-hash-table 16)))
                (for-each
                 (lambda (loc)
                   (let* ((u (list-ref loc 0))
                          (sl (list-ref loc 1))
                          (sc (list-ref loc 2))
                          (el (list-ref loc 3))
                          (ec (list-ref loc 4))
                          (skey (list u sl sc el ec)))
                     (unless (hash-ref seen-spans skey #f)
                       (let ((replacement (rename-text-for-loc ws target loc canonical-new)))
                         (when replacement
                           (hash-set! seen-spans skey #t)
                           (let ((edit `(obj ("range" . ,(lsp-range sl sc el ec))
                                             ("newText" . ,replacement))))
                             (hash-set! by-uri u (cons edit (hash-ref by-uri u '())))))))))
                 locs)
                (let ((changes '()))
                  (hash-for-each
                   (lambda (u edits)
                     (set! changes (cons (cons u `(arr ,@(reverse edits))) changes)))
                   by-uri)
                  `(obj ("changes" . (obj ,@changes))))))))))

;; ============================================================================
;; Document Symbol & Workspace Symbol
;; ============================================================================

(define (safe-lsp-symbol-name name)
  (if (and (string? name) (> (string-length (string-trim-both name)) 0))
      name
      "||"))

(define (binding->doc-symbol b)
  (let ((children (map binding->doc-symbol (binding-children b))))
    `(obj ("name" . ,(safe-lsp-symbol-name (binding-name b)))
          ("detail" . ,(binding-signature b))
          ("kind" . ,(binding-kind->lsp-sym-kind (binding-kind b)))
          ("range" . ,(lsp-range (binding-fsl b) (binding-fsc b)
                                 (binding-fel b) (binding-fec b)))
          ("selectionRange" . ,(lsp-range (binding-sl b) (binding-sc b)
                                          (binding-el b) (binding-ec b)))
          ,@(if (pair? children)
                `(("children" . (arr ,@children)))
                '()))))

(define (compute-document-symbols analysis)
  (let ((top-list '()))
    (for-each
     (lambda (b)
       (when (binding-top? b)
         (set! top-list (cons (binding->doc-symbol b) top-list))))
     (analysis-bindings analysis))
    `(arr ,@(reverse top-list))))

(define (compute-workspace-symbols ws query)
  (let ((matches (ws-find-all-symbols ws query)))
    `(arr ,@(map (lambda (pair)
                   (let* ((uri (car pair))
                          (b (cdr pair))
                          (ana (ws-get-analysis ws uri))
                          (cname (if (and ana (analysis-module-name ana))
                                     (format-module-name (analysis-module-name ana))
                                     "")))
                     `(obj ("name" . ,(safe-lsp-symbol-name (binding-name b)))
                           ("kind" . ,(binding-kind->lsp-sym-kind (binding-kind b)))
                           ("containerName" . ,cname)
                           ("location" . ,(lsp-location uri
                                                        (binding-sl b) (binding-sc b)
                                                        (binding-el b) (binding-ec b))))))
                 matches))))

;; ============================================================================
;; Signature Help
;; ============================================================================

(define (call-is-closed? source call)
  (let* ((ltxt (extract-line-text source (call-el call)))
         (idx (utf16-col->string-index ltxt (call-ec call))))
    (and (> idx 0)
         (<= idx (string-length ltxt))
         (let ((ch (string-ref ltxt (- idx 1))))
           (or (char=? ch #\)) (char=? ch #\]))))))

(define (find-innermost-call analysis line col)
  (let ((src (analysis-source analysis))
        (best #f))
    (for-each
     (lambda (c)
       ;; Cheap O(1) coordinate filter FIRST; only inspect source text when cursor is at exact end col
       (when (and (or (> line (call-sl c))
                      (and (= line (call-sl c)) (> col (call-sc c))))
                  (pos<=? line col (call-el c) (call-ec c)))
         (let ((at-end? (and (= line (call-el c)) (= col (call-ec c)))))
           (when (or (not at-end?) (not (call-is-closed? src c)))
             (if (or (not best)
                     (pos<=? (call-sl best) (call-sc best) (call-sl c) (call-sc c)))
                 (set! best c))))))
     (analysis-calls analysis))
    best))

(define (compute-active-param-index arg-nodes line col)
  (let loop ((xs arg-nodes) (idx 0))
    (if (null? xs)
        idx
        (let ((a (car xs)))
          (cond
            ((pos-in-range? line col (node-sl a) (node-sc a) (node-el a) (node-ec a))
             idx)
            ((pos<=? line col (node-sl a) (node-sc a))
             idx)
            (else
             (loop (cdr xs) (+ idx 1))))))))

(define (sig-marker-keyword? s)
  (or (string=? s "#:optional") (string=? s ":optional")
      (string=? s "#:key") (string=? s ":key")
      (string=? s "#:rest") (string=? s ":rest")
      (string=? s "#:allow-other-keys") (string=? s ":allow-other-keys")))

(define (split-sig-tokens inner)
  ;; Split signature interior on whitespace while keeping parenthesized `(var default)` intact
  (let ((n (string-length inner))
        (acc '()))
    (let loop ((i 0) (start #f) (pdepth 0))
      (cond
        ((>= i n)
         (when start (set! acc (cons (substring inner start n) acc)))
         (reverse acc))
        (else
         (let ((c (string-ref inner i)))
           (cond
             ((char=? c #\()
              (loop (+ i 1) (or start i) (+ pdepth 1)))
             ((char=? c #\))
              (loop (+ i 1) (or start i) (max 0 (- pdepth 1))))
             ((and (= pdepth 0) (char-whitespace? c))
              (when start (set! acc (cons (substring inner start i) acc)))
              (loop (+ i 1) #f 0))
             (else
              (loop (+ i 1) (or start i) pdepth)))))))))

(define (extract-sig-params sig-str)
  ;; "(foo a #:optional (b 1) . rest)" -> '("a" "(b 1)" ". rest")
  (let* ((trimmed (string-trim-both sig-str))
         (n (string-length trimmed)))
    (if (and (>= n 2) (char=? (string-ref trimmed 0) #\() (char=? (string-ref trimmed (- n 1)) #\)))
        (let* ((inner (string-trim-both (substring trimmed 1 (- n 1))))
               (parts (split-sig-tokens inner)))
          (if (pair? parts)
              (let loop ((xs (cdr parts)) (acc '()))
                (cond
                  ((null? xs) (reverse acc))
                  ((sig-marker-keyword? (car xs))
                   (loop (cdr xs) acc))
                  ((and (string=? (car xs) ".") (pair? (cdr xs)))
                   (loop (cddr xs) (cons (string-append ". " (cadr xs)) acc)))
                  (else
                   (loop (cdr xs) (cons (car xs) acc)))))
              '()))
        '())))

(define (find-callee-ref analysis call)
  (let ((cname (call-callee-name call))
        (csl (call-sl call))
        (csc (call-sc call))
        (cel (call-el call))
        (cec (call-ec call))
        (best #f))
    (for-each
     (lambda (r)
       (when (and (string=? (ref-name r) cname)
                  (pos-in-range? (ref-sl r) (ref-sc r) csl csc cel cec)
                  (or (not best)
                      (pos<=? (ref-sl r) (ref-sc r) (ref-sl best) (ref-sc best))))
         (set! best r)))
     (analysis-references analysis))
    best))

(define (compute-signature-help ws analysis line col)
  (let ((call (find-innermost-call analysis line col)))
    (if (not call)
        'null
        (let* ((cname (call-callee-name call))
               (pidx (compute-active-param-index (call-arg-nodes call) line col))
               (cref (find-callee-ref analysis call))
               (sig #f)
               (doc #f))
          ;; Resolve callee signature using lexical ref first, then top-level/imported/builtin fallback
          (cond
            ((and cref (integer? (ref-target-id cref)))
             (let ((b (hashv-ref (analysis-binding-by-id analysis) (ref-target-id cref) #f)))
               (when b
                 (set! sig (binding-signature b))
                 (set! doc (binding-doc b)))))
            ((and cref (pair? (ref-target-id cref)) (eq? (car (ref-target-id cref)) 'imported))
             (let* ((tid (ref-target-id cref))
                    (found (ws-lookup-module-binding ws (cadr tid) (cddr tid))))
               (if found
                   (begin
                     (set! sig (binding-signature (cdr found)))
                     (set! doc (binding-doc (cdr found))))
                   (let ((bi (lookup-builtin (cddr tid))))
                     (when bi
                       (set! sig (builtin-signature bi))
                       (set! doc (builtin-doc bi)))))))
            ((and cref (eq? (ref-target-id cref) 'builtin))
             (let ((bi (lookup-builtin cname)))
               (when bi
                 (set! sig (builtin-signature bi))
                 (set! doc (builtin-doc bi)))))
            (else
             (let ((local-b (hash-ref (analysis-top-bindings analysis) cname #f)))
               (cond
                 (local-b
                  (set! sig (binding-signature local-b))
                  (set! doc (binding-doc local-b)))
                 ((hash-ref (analysis-imported-syms analysis) cname #f)
                  => (lambda (imp)
                       (let ((found (ws-lookup-module-binding ws (car imp) (cdr imp))))
                         (when found
                           (set! sig (binding-signature (cdr found)))
                           (set! doc (binding-doc (cdr found)))))))
                 (else
                  (let ((bi (lookup-builtin cname)))
                    (when bi
                      (set! sig (builtin-signature bi))
                      (set! doc (builtin-doc bi)))))))))
          (if (not sig)
              'null
              (let ((params (extract-sig-params sig)))
                `(obj ("signatures" .
                       (arr (obj ("label" . ,sig)
                                 ,@(if (and doc (> (string-length doc) 0))
                                       `(("documentation" . (obj ("kind" . "markdown") ("value" . ,doc))))
                                       '())
                                 ("parameters" .
                                  (arr ,@(map (lambda (p) `(obj ("label" . ,p))) params))))))
                      ("activeSignature" . 0)
                      ("activeParameter" . ,(min pidx (max 0 (- (length params) 1)))))))))))

;; ============================================================================
;; Formatting & Range Formatting
;; ============================================================================

(define (document-end-pos source)
  (offset->line-col source (string-length source)))

(define (compute-formatting analysis start-line end-line end-col)
  (let ((src (analysis-source analysis)))
    (if (and start-line end-line)
        (let ((raw-el (if (and end-col (> end-line start-line) (= end-col 0))
                          (- end-line 1)
                          end-line)))
          (if (or (< raw-el 0) (< raw-el start-line))
              '(arr)
              (let* ((sl (max 0 start-line))
                     (res (format-guile-range-slice src sl raw-el))
                     (formatted-slice (car res))
                     (orig-lines (cdr res))
                     (nlines (length orig-lines)))
                (if (or (= nlines 0) (>= sl nlines))
                    '(arr)
                    (let* ((el (min raw-el (- nlines 1)))
                           (eol (detect-eol src))
                           (orig-sub (let loop ((xs orig-lines) (idx 0) (acc '()))
                                       (cond
                                         ((null? xs) (reverse acc))
                                         ((> idx el) (reverse acc))
                                         ((>= idx sl) (loop (cdr xs) (+ idx 1) (cons (car xs) acc)))
                                         (else (loop (cdr xs) (+ idx 1) acc)))))
                           (orig-slice (string-join orig-sub eol))
                           (last-orig (list-ref orig-lines el))
                           (last-col (string-index->utf16-col last-orig (string-length last-orig))))
                      (if (string=? formatted-slice orig-slice)
                          '(arr)
                          `(arr (obj ("range" . ,(lsp-range sl 0 el last-col))
                                     ("newText" . ,formatted-slice)))))))))
        (let ((formatted (format-guile-source src)))
          (if (string=? formatted src)
              '(arr)
              (let ((ep (document-end-pos src)))
                `(arr (obj ("range" . ,(lsp-range 0 0 (car ep) (cdr ep)))
                           ("newText" . ,formatted)))))))))

;; ============================================================================
;; Folding Ranges
;; ============================================================================

(define (full-line-comment-in-line? ltxt sc)
  (let ((idx (utf16-col->string-index ltxt sc)))
    (let loop ((i 0))
      (cond
        ((>= i idx) #t)
        ((or (char=? (string-ref ltxt i) #\space)
             (char=? (string-ref ltxt i) #\tab))
         (loop (+ i 1)))
        (else #f)))))

(define (compute-folding-ranges analysis)
  (let* ((src (analysis-source analysis))
         (lvec (split-lines-vec src))
         (pr (analysis-parse-result analysis))
         (forms (parse-result-forms pr))
         (comments (parse-result-comments pr))
         (ranges '()))
    (define (walk node)
      (when (and (or (eq? (node-kind node) 'list) (eq? (node-kind node) 'vector))
                 (> (node-el node) (node-sl node)))
        (set! ranges (cons `(obj ("startLine" . ,(node-sl node))
                                 ("endLine" . ,(node-el node))
                                 ("kind" . "region"))
                           ranges)))
      (for-each walk (node-children node)))
    (for-each walk forms)

    ;; Group consecutive full-line `;` comments into comment folding ranges
    (let loop ((cs comments) (run-start #f) (run-end #f))
      (cond
        ((null? cs)
         (when (and run-start (> run-end run-start))
           (set! ranges (cons `(obj ("startLine" . ,run-start)
                                    ("endLine" . ,run-end)
                                    ("kind" . "comment"))
                              ranges))))
        (else
         (let ((c (car cs)))
           (if (and (eq? (comment-kind c) 'line)
                    (full-line-comment-in-line? (line-vec-ref lvec (comment-sl c)) (comment-sc c)))
               (if (and run-start (= (comment-sl c) (+ run-end 1)))
                   (loop (cdr cs) run-start (comment-sl c))
                   (begin
                     (when (and run-start (> run-end run-start))
                       (set! ranges (cons `(obj ("startLine" . ,run-start)
                                                ("endLine" . ,run-end)
                                                ("kind" . "comment"))
                                          ranges)))
                     (loop (cdr cs) (comment-sl c) (comment-sl c))))
               (begin
                 (when (and run-start (> run-end run-start))
                   (set! ranges (cons `(obj ("startLine" . ,run-start)
                                            ("endLine" . ,run-end)
                                            ("kind" . "comment"))
                                      ranges)))
                 (when (and (not (eq? (comment-kind c) 'line))
                            (> (comment-el c) (comment-sl c)))
                   (set! ranges (cons `(obj ("startLine" . ,(comment-sl c))
                                            ("endLine" . ,(comment-el c))
                                            ("kind" . "comment"))
                                      ranges)))
                 (loop (cdr cs) #f #f)))))))
    `(arr ,@(reverse ranges))))

;; ============================================================================
;; Semantic Tokens (Full)
;; Legend tokenTypes:
;;   0=keyword, 1=function, 2=macro, 3=parameter, 4=variable,
;;   5=string,  6=number,   7=comment, 8=operator, 9=namespace
;; Legend tokenModifiers:
;;   bit 0 (1)=declaration, bit 1 (2)=definition, bit 2 (4)=defaultLibrary
;; ============================================================================

(define (compute-semantic-tokens analysis)
  (let* ((src (analysis-source analysis))
         (pr (analysis-parse-result analysis))
         (toks (parse-result-tokens pr))
         (comments (parse-result-comments pr))
         (datum-comments (parse-result-datum-comments pr))
         (ref-map (make-hash-table 256))
         (bmap (analysis-binding-by-id analysis))
         (lvec #f)
         (raw '()))

    (define (get-lvec!)
      (unless lvec (set! lvec (split-lines-vec src)))
      lvec)

    (define (in-datum-comment? sl sc)
      (let loop ((ds datum-comments))
        (if (null? ds)
            #f
            (let* ((d (car ds))
                   (dsl (vector-ref d 0))
                   (dsc (vector-ref d 1))
                   (del (vector-ref d 2))
                   (dec (vector-ref d 3)))
              (if (and (pos<=? dsl dsc sl sc)
                       (or (< sl del) (and (= sl del) (< sc dec))))
                  #t
                  (loop (cdr ds)))))))

    (define (emit-multiline-comment! sl sc el ec)
      (if (= sl el)
          (let ((len (- ec sc)))
            (when (> len 0)
              (set! raw (cons (list sl sc len 7 0) raw))))
          (let ((lv (get-lvec!)))
            (let loop ((ln sl))
              (when (<= ln el)
                (let* ((ltxt (line-vec-ref lv ln))
                       (line-u16 (string-index->utf16-col ltxt (string-length ltxt)))
                       (s (if (= ln sl) sc 0))
                       (e (if (= ln el) ec line-u16))
                       (len (- e s)))
                  (when (> len 0)
                    (set! raw (cons (list ln s len 7 0) raw))))
                (loop (+ ln 1)))))))

    ;; Index refs by "line:col" for O(1) lookup
    (for-each
     (lambda (r)
       (hash-set! ref-map
                  (string-append (number->string (ref-sl r)) ":" (number->string (ref-sc r)))
                  r))
     (analysis-references analysis))

    (for-each
     (lambda (t)
       (when (and (= (tok-sl t) (tok-el t))
                  (not (in-datum-comment? (tok-sl t) (tok-sc t))))
         (let ((len (- (tok-ec t) (tok-sc t)))
               (k (tok-kind t)))
           (when (> len 0)
             (cond
               ((eq? k 'string)
                (set! raw (cons (list (tok-sl t) (tok-sc t) len 5 0) raw)))
               ((eq? k 'number)
                (set! raw (cons (list (tok-sl t) (tok-sc t) len 6 0) raw)))
               ((or (eq? k 'keyword) (eq? k 'boolean))
                (set! raw (cons (list (tok-sl t) (tok-sc t) len 0 0) raw)))
               ((eq? k 'symbol)
                (let* ((nm (tok-text t))
                       (key (string-append (number->string (tok-sl t)) ":" (number->string (tok-sc t))))
                       (r (hash-ref ref-map key #f)))
                  (cond
                    ((and r (integer? (ref-target-id r)))
                     (let ((b (hashv-ref bmap (ref-target-id r) #f)))
                       (when b
                         (let ((tt (cond ((eq? (binding-kind b) 'function) 1)
                                         ((eq? (binding-kind b) 'macro) 2)
                                         ((eq? (binding-kind b) 'parameter) 3)
                                         (else 4)))
                               (mod (if (and (= (tok-sl t) (binding-sl b))
                                             (= (tok-sc t) (binding-sc b)))
                                        1
                                        0)))
                           (set! raw (cons (list (tok-sl t) (tok-sc t) len tt mod) raw))))))
                    ((and r (is-special-form? nm)
                          (or (eq? (ref-target-id r) 'builtin) (pair? (ref-target-id r))))
                     (set! raw (cons (list (tok-sl t) (tok-sc t) len 0 4) raw)))
                    ((and r (eq? (ref-target-id r) 'builtin))
                     (set! raw (cons (list (tok-sl t) (tok-sc t) len 1 4) raw)))
                    ((and r (pair? (ref-target-id r)))
                     (set! raw (cons (list (tok-sl t) (tok-sc t) len 1 0) raw)))))))))))
     toks)

    (for-each
     (lambda (c)
       (unless (in-datum-comment? (comment-sl c) (comment-sc c))
         (emit-multiline-comment! (comment-sl c) (comment-sc c) (comment-el c) (comment-ec c))))
     comments)

    (for-each
     (lambda (dc)
       (emit-multiline-comment! (vector-ref dc 0) (vector-ref dc 1) (vector-ref dc 2) (vector-ref dc 3)))
     datum-comments)

    (let ((sorted (sort raw
                        (lambda (a b)
                          (or (< (car a) (car b))
                              (and (= (car a) (car b))
                                   (or (< (cadr a) (cadr b))
                                       (and (= (cadr a) (cadr b))
                                            (> (caddr a) (caddr b))))))))))
      (let loop ((xs sorted) (prev-line 0) (prev-col 0) (last-ln -1) (last-end 0) (data '()))
        (if (null? xs)
            `(obj ("data" . (arr ,@(reverse data))))
            (let* ((item (car xs))
                   (ln (list-ref item 0))
                   (sc (list-ref item 1))
                   (len (list-ref item 2))
                   (tt (list-ref item 3))
                   (mod (list-ref item 4)))
              ;; Skip overlapping tokens (e.g. nested #; inside #;) per LSP 3.17 spec
              (if (and (= ln last-ln) (< sc last-end))
                  (loop (cdr xs) prev-line prev-col last-ln last-end data)
                  (let* ((dl (- ln prev-line))
                         (dc (if (= dl 0) (- sc prev-col) sc)))
                    (loop (cdr xs) ln sc ln (+ sc len)
                          (cons mod (cons tt (cons len (cons dc (cons dl data))))))))))))))

;; ============================================================================
;; Main JSON-RPC 2.0 Event Loop
;; ============================================================================

(define (run-guile-lsp extra-load-paths log-file)
  (ensure-utf8-stdio!)
  (when (and log-file (> (string-length log-file) 0))
    (catch #t
      (lambda () (set! *log-port* (open-output-file log-file)))
      (lambda _ (set! *log-port* #f))))
  (let ((ws (make-workspace))
        (in (current-input-port))
        (running #t)
        (initialized? #f)
        (shutdown-req #f))
    (define (safe-send-error id code message)
      (catch #t
        (lambda () (send-error id code message))
        (lambda _ (set! running #f))))
    (define (safe-send-response id result)
      (unless (eq? id 'no-id)
        (catch #t
          (lambda () (send-response id result))
          (lambda _ (set! running #f)))))
    (define (publish-dependent-diags! changed-uri mod-parts)
      (when mod-parts
        (hash-for-each
         (lambda (u _open)
           (unless (string=? u changed-uri)
             (let ((a (ws-get-analysis ws u)))
               (when (and a (any (lambda (im) (equal? (import-mod-parts im) mod-parts))
                                 (analysis-imports a)))
                 (publish-diagnostics! u (analysis-diagnostics a))))))
         (ws-open-docs ws))))
    (for-each (lambda (p) (ws-add-load-path! ws p)) extra-load-paths)
    (let loop ()
      (when running
        (let ((msg (catch #t
                     (lambda () (read-lsp-message-ex in))
                     (lambda (key . args)
                       (lsp-log "transport read error: ~a ~a" key args)
                       (if (or (eq? key 'json-depth-exceeded)
                               (eq? key 'json-parse-error))
                           'parse-error
                           'eof)))))
          (cond
            ((eq? msg 'eof)
             (set! running #f))
            ((eq? msg 'frame-desync)
             (lsp-log "framing desync; closing connection")
             (safe-send-error 'null -32600 "Invalid or desynchronized LSP frame")
             (set! running #f))
            ((eq? msg 'invalid-frame)
             (safe-send-error 'null -32600 "Invalid Content-Length header"))
            ((eq? msg 'parse-error)
             (safe-send-error 'null -32700 "Parse error"))
            ((not (json-obj? msg))
             (safe-send-error 'null -32600 "Invalid Request"))
            (else
             (let* ((raw-m  (json-ref msg "method" #f))
                    (method (if (string? raw-m) raw-m #f))
                    (id     (json-ref msg "id" 'no-id))
                    (raw-p  (json-ref msg "params" '(obj)))
                    (params (if (json-obj? raw-p) raw-p '(obj))))
                (cond
                  ((not method)
                   (unless (eq? id 'no-id)
                     (safe-send-error id -32600 "Invalid Request: missing method")))
                  ((and (not initialized?)
                        (not (string=? method "initialize"))
                        (not (string=? method "exit")))
                   (unless (eq? id 'no-id)
                     (safe-send-error id -32002 "Server not initialized")))
                  ((and shutdown-req (not (string=? method "exit")))
                   (unless (eq? id 'no-id)
                     (safe-send-error id -32600 "Server is shutting down")))
                  (else
                (catch #t
                  (lambda ()
                    (cond
                      ((string=? method "initialize")
                       (set! initialized? #t)
                       (let ((ruri (json-ref-string params "rootUri" ""))
                             (wfs  (json-ref params "workspaceFolders" 'null))
                             (init-opts (let ((o (json-ref params "initializationOptions" '(obj))))
                                          (if (json-obj? o) o '(obj)))))
                         (when (> (string-length ruri) 0)
                           (let ((rp (uri->path ruri)))
                             (when rp (ws-add-root! ws rp))))
                         (when (json-arr? wfs)
                           (for-each
                            (lambda (wf)
                              (let ((u (json-ref-string wf "uri" "")))
                                (when (> (string-length u) 0)
                                  (ws-add-root! ws (uri->path u)))))
                            (cdr wfs)))
                         (let ((lps (json-ref init-opts "loadPaths" '(arr))))
                           (when (json-arr? lps)
                             (for-each
                              (lambda (p) (when (string? p) (ws-add-load-path! ws p)))
                              (cdr lps))))
                         (ws-scan-roots! ws)
                         (let ((mcnt 0) (dcnt 0))
                           (hash-for-each (lambda (_k _v) (set! mcnt (+ mcnt 1))) (ws-mod-to-uri ws))
                           (hash-for-each (lambda (_k _v) (set! dcnt (+ dcnt 1))) (ws-all-docs ws))
                           (lsp-log "initialized v~a roots=~a files=~a modules=~a byte-strings=~a"
                                    *lsp-version* (ws-roots ws) dcnt mcnt *byte-strings?*)))
                       (safe-send-response
                        id
                        `(obj
                          ("capabilities" .
                           (obj ("textDocumentSync" .
                                 (obj ("openClose" . #t)
                                      ("change" . 1)
                                      ("save" . (obj ("includeText" . #t)))))
                                ("hoverProvider" . #t)
                                ("completionProvider" .
                                 (obj ("triggerCharacters" . (arr "(" ":" "-" "/"))))
                                ("definitionProvider" . #t)
                                ("referencesProvider" . #t)
                                ("renameProvider" . (obj ("prepareProvider" . #t)))
                                ("documentSymbolProvider" . #t)
                                ("workspaceSymbolProvider" . #t)
                                ("signatureHelpProvider" .
                                 (obj ("triggerCharacters" . (arr "(" " "))))
                                ("documentHighlightProvider" . #t)
                                ("documentFormattingProvider" . #t)
                                ("documentRangeFormattingProvider" . #t)
                                ("foldingRangeProvider" . #t)
                                ("semanticTokensProvider" .
                                 (obj ("legend" .
                                       (obj ("tokenTypes" .
                                             (arr "keyword" "function" "macro" "parameter"
                                                  "variable" "string" "number" "comment"
                                                  "operator" "namespace"))
                                            ("tokenModifiers" .
                                             (arr "declaration" "definition" "defaultLibrary"))))
                                      ("full" . #t)))))
                          ("serverInfo" .
                           (obj ("name" . "guile-lsp")
                                ("version" . ,*lsp-version*))))))

                      ((string=? method "initialized")
                       #t)

                      ((string=? method "$/cancelRequest")
                       #t)

                      ((string=? method "textDocument/didOpen")
                       (let ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                             (txt (json-ref-path params '("textDocument" "text") #f)))
                         (when (and (> (string-length uri) 0) (string? txt))
                           (let* ((prev (ws-get-analysis ws uri))
                                  (old-mod (and prev (analysis-module-name prev)))
                                  (old-exps (and prev (analysis-exports prev)))
                                  (ana (ws-open-document! ws uri txt))
                                  (new-mod (analysis-module-name ana))
                                  (new-exps (analysis-exports ana)))
                             (publish-diagnostics! uri (analysis-diagnostics ana))
                             (when (and old-mod (not (equal? old-mod new-mod)))
                               (publish-dependent-diags! uri old-mod))
                             (when (and new-mod (or (not prev)
                                                    (not (equal? old-mod new-mod))
                                                    (not (equal? old-exps new-exps))))
                               (publish-dependent-diags! uri new-mod))))))

                      ((string=? method "textDocument/didChange")
                       (let* ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                              (changes (json-ref params "contentChanges" '(arr))))
                         (when (and (> (string-length uri) 0) (json-arr? changes) (pair? (cdr changes)))
                           (let ((txt (json-ref (car (reverse (cdr changes))) "text" #f)))
                             (when (string? txt)
                               (let* ((prev (ws-get-analysis ws uri))
                                      (old-mod (and prev (analysis-module-name prev)))
                                      (old-exps (and prev (analysis-exports prev)))
                                      (ana (ws-update-document! ws uri txt))
                                      (new-mod (analysis-module-name ana))
                                      (new-exps (analysis-exports ana)))
                                 (publish-diagnostics! uri (analysis-diagnostics ana))
                                 (when (and old-mod (not (equal? old-mod new-mod)))
                                   (publish-dependent-diags! uri old-mod))
                                 (when (and new-mod (or (not prev)
                                                        (not (equal? old-mod new-mod))
                                                        (not (equal? old-exps new-exps))))
                                   (publish-dependent-diags! uri new-mod))))))))

                      ((string=? method "textDocument/didSave")
                       (let* ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                              (txt (json-ref params "text" 'null)))
                         (when (and (> (string-length uri) 0) (string? txt))
                           (let* ((prev (ws-get-analysis ws uri))
                                  (old-mod (and prev (analysis-module-name prev)))
                                  (old-exps (and prev (analysis-exports prev)))
                                  (ana (ws-update-document! ws uri txt))
                                  (new-mod (analysis-module-name ana))
                                  (new-exps (analysis-exports ana)))
                             (publish-diagnostics! uri (analysis-diagnostics ana))
                             (when (and old-mod (not (equal? old-mod new-mod)))
                               (publish-dependent-diags! uri old-mod))
                             (when (and new-mod (or (not prev)
                                                    (not (equal? old-mod new-mod))
                                                    (not (equal? old-exps new-exps))))
                               (publish-dependent-diags! uri new-mod))))))

                      ((string=? method "textDocument/didClose")
                       (let ((uri (json-ref-path-string params '("textDocument" "uri") "")))
                         (when (> (string-length uri) 0)
                           (let ((affected (ws-close-document! ws uri)))
                             (publish-diagnostics! uri '())
                             (for-each (lambda (m) (publish-dependent-diags! uri m)) affected)))))

                      ((string=? method "workspace/didChangeWatchedFiles")
                       (let ((changes (json-ref params "changes" '(arr))))
                         (when (json-arr? changes)
                           (for-each
                            (lambda (ch)
                              (let* ((u (json-ref-string ch "uri" ""))
                                     (tp (json-ref-int ch "type" 0))
                                     (p (and (> (string-length u) 0) (uri->path u))))
                                (when (and p (scheme-file? p))
                                  (when (or (= tp 1) (= tp 3))
                                    (ws-invalidate-neg-cache! ws))
                                  (if (= tp 3)
                                      (let ((old-mod (ws-delete-document! ws u)))
                                        (publish-dependent-diags! u old-mod))
                                      (unless (hash-ref (ws-open-docs ws) u #f)
                                        (let ((src (and (ws-path-allowed? ws p) (read-file-contents p))))
                                          (when src
                                            (let ((affected (ws-index-disk-document! ws u src)))
                                              (for-each (lambda (m) (publish-dependent-diags! u m))
                                                        affected)))))))))
                            (cdr changes)))))

                      ((string=? method "textDocument/hover")
                       (let* ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                              (ln  (json-ref-path-int params '("position" "line") 0))
                              (ch  (json-ref-path-int params '("position" "character") 0))
                              (ana (ws-get-analysis ws uri)))
                         (safe-send-response id (if ana (compute-hover ws ana ln ch) 'null))))

                      ((string=? method "textDocument/completion")
                       (let* ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                              (ln  (json-ref-path-int params '("position" "line") 0))
                              (ch  (json-ref-path-int params '("position" "character") 0))
                              (ana (ws-get-analysis ws uri)))
                         (safe-send-response id (if ana (compute-completion ws ana ln ch) '(arr)))))

                      ((string=? method "textDocument/definition")
                       (let* ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                              (ln  (json-ref-path-int params '("position" "line") 0))
                              (ch  (json-ref-path-int params '("position" "character") 0))
                              (ana (ws-get-analysis ws uri)))
                         (safe-send-response id (if ana (compute-definition ws ana ln ch) 'null))))

                      ((string=? method "textDocument/references")
                       (let* ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                              (ln  (json-ref-path-int params '("position" "line") 0))
                              (ch  (json-ref-path-int params '("position" "character") 0))
                              (inc (not (eq? (json-ref-path params '("context" "includeDeclaration") #t) #f)))
                              (ana (ws-get-analysis ws uri)))
                         (safe-send-response id (if ana (compute-references ws ana ln ch inc) '(arr)))))

                      ((string=? method "textDocument/prepareRename")
                       (let* ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                              (ln  (json-ref-path-int params '("position" "line") 0))
                              (ch  (json-ref-path-int params '("position" "character") 0))
                              (ana (ws-get-analysis ws uri)))
                         (safe-send-response id (if ana (compute-prepare-rename ws ana ln ch) 'null))))

                      ((string=? method "textDocument/rename")
                       (let* ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                              (ln  (json-ref-path-int params '("position" "line") 0))
                              (ch  (json-ref-path-int params '("position" "character") 0))
                              (nn  (json-ref-string params "newName" ""))
                              (ana (ws-get-analysis ws uri)))
                         (safe-send-response id (if (and ana (> (string-length nn) 0))
                                                    (compute-rename ws ana ln ch nn)
                                                    'null))))

                      ((string=? method "textDocument/documentSymbol")
                       (let* ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                              (ana (ws-get-analysis ws uri)))
                         (safe-send-response id (if ana (compute-document-symbols ana) '(arr)))))

                      ((string=? method "workspace/symbol")
                       (let ((q (json-ref-string params "query" "")))
                         (safe-send-response id (compute-workspace-symbols ws q))))

                      ((string=? method "textDocument/signatureHelp")
                       (let* ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                              (ln  (json-ref-path-int params '("position" "line") 0))
                              (ch  (json-ref-path-int params '("position" "character") 0))
                              (ana (ws-get-analysis ws uri)))
                         (safe-send-response id (if ana (compute-signature-help ws ana ln ch) 'null))))

                      ((string=? method "textDocument/documentHighlight")
                       (let* ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                              (ln  (json-ref-path-int params '("position" "line") 0))
                              (ch  (json-ref-path-int params '("position" "character") 0))
                              (ana (ws-get-analysis ws uri)))
                         (safe-send-response id (if ana (compute-document-highlight ws ana ln ch) '(arr)))))

                      ((string=? method "textDocument/formatting")
                       (let* ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                              (ana (ws-get-analysis ws uri)))
                         (safe-send-response id (if ana (compute-formatting ana #f #f #f) '(arr)))))

                      ((string=? method "textDocument/rangeFormatting")
                       (let* ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                              (sl  (json-ref-path-int params '("range" "start" "line") 0))
                              (el  (json-ref-path-int params '("range" "end" "line") 0))
                              (ec  (json-ref-path-int params '("range" "end" "character") 0))
                              (ana (ws-get-analysis ws uri)))
                         (safe-send-response id (if ana (compute-formatting ana sl el ec) '(arr)))))

                      ((string=? method "textDocument/foldingRange")
                       (let* ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                              (ana (ws-get-analysis ws uri)))
                         (safe-send-response id (if ana (compute-folding-ranges ana) '(arr)))))

                      ((string=? method "textDocument/semanticTokens/full")
                       (let* ((uri (json-ref-path-string params '("textDocument" "uri") ""))
                              (ana (ws-get-analysis ws uri)))
                         (safe-send-response id (if ana (compute-semantic-tokens ana) '(obj ("data" . (arr)))))))

                      ((string=? method "shutdown")
                       (set! shutdown-req #t)
                       (safe-send-response id 'null))

                      ((string=? method "exit")
                       (set! running #f))

                      (else
                       (unless (eq? id 'no-id)
                         (safe-send-error id -32601 (string-append "Method not found: " method))))))
                  (lambda (key . args)
                    (lsp-log "error handling ~a: ~a ~a" method key args)
                    (unless (eq? id 'no-id)
                      (safe-send-error id -32603 (format #f "Internal error: ~a ~a" key args))))))))))
          (loop))))
    (when *log-port*
      (catch #t (lambda () (close-output-port *log-port*)) (lambda _ #f)))
    (exit (if shutdown-req 0 1))))
