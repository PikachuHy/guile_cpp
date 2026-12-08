;; ============================================================================
;; guile-lsp/analyzer.scm — Lexical Scope, Binding, Module & Semantic Analyzer
;;
;; Produces an analysis record:
;;   #(analysis
;;      uri             ; 1
;;      source          ; 2
;;      parse-result    ; 3
;;      module-name     ; 4: list of strings e.g. '("plang" "parser") or #f
;;      imports         ; 5: list of #(import mod-parts prefix select rename sl sc el ec)
;;      exports         ; 6: list of strings
;;      bindings        ; 7: list of #(binding id name kind sl sc el ec fsl fsc fel fec sig mina maxa doc scope-id top? exported? children)
;;      binding-by-id   ; 8: hash-table id -> binding
;;      top-bindings    ; 9: hash-table name -> binding
;;      references      ; 10: list of #(ref name sl sc el ec target-id scope-env)
;;      calls           ; 11: list of #(call callee-name sl sc el ec arg-nodes)
;;      diagnostics     ; 12: list of diag
;;      imported-syms   ; 13: hash-table name -> (mod-parts . orig-name)
;;      export-aliases) ; 14: hash-table external-name -> internal-name
;; ============================================================================

(define-module (guile-lsp analyzer)
  #:use-module (srfi srfi-1)
  #:use-module (srfi srfi-13)
  #:use-module (guile-lsp compat)
  #:use-module (guile-lsp parser)
  #:use-module (guile-lsp builtins)
  #:export (analyze-guile-document
            analysis-uri
            analysis-source
            analysis-parse-result
            analysis-module-name
            analysis-imports
            analysis-exports
            analysis-bindings
            analysis-binding-by-id
            analysis-top-bindings
            analysis-references
            analysis-calls
            analysis-diagnostics
            analysis-imported-syms
            analysis-export-aliases
            binding-id
            binding-name
            binding-kind
            binding-sl
            binding-sc
            binding-el
            binding-ec
            binding-fsl
            binding-fsc
            binding-fel
            binding-fec
            binding-signature
            binding-min-arity
            binding-max-arity
            binding-doc
            binding-scope-id
            binding-top?
            binding-exported?
            binding-children
            ref-name
            ref-sl
            ref-sc
            ref-el
            ref-ec
            ref-target-id
            ref-scope-env
            import-mod-parts
            import-prefix
            import-sl
            import-sc
            import-el
            import-ec
            call-callee-name
            call-sl
            call-sc
            call-el
            call-ec
            call-arg-nodes
            pos<=?
            pos-in-range?
            format-module-name))

;; Analysis accessors
(define (analysis-uri a) (vector-ref a 1))
(define (analysis-source a) (vector-ref a 2))
(define (analysis-parse-result a) (vector-ref a 3))
(define (analysis-module-name a) (vector-ref a 4))
(define (analysis-imports a) (vector-ref a 5))
(define (analysis-exports a) (vector-ref a 6))
(define (analysis-bindings a) (vector-ref a 7))
(define (analysis-binding-by-id a) (vector-ref a 8))
(define (analysis-top-bindings a) (vector-ref a 9))
(define (analysis-references a) (vector-ref a 10))
(define (analysis-calls a) (vector-ref a 11))
(define (analysis-diagnostics a) (vector-ref a 12))
(define (analysis-imported-syms a) (vector-ref a 13))
(define (analysis-export-aliases a)
  (if (> (vector-length a) 14) (vector-ref a 14) #f))

;; Binding accessors
(define (make-binding id name kind sl sc el ec fsl fsc fel fec sig mina maxa doc scope-id top? exported? children)
  (vector 'binding id name kind sl sc el ec fsl fsc fel fec sig mina maxa doc scope-id top? exported? children))
(define (binding-id b) (vector-ref b 1))
(define (binding-name b) (vector-ref b 2))
(define (binding-kind b) (vector-ref b 3))
(define (binding-sl b) (vector-ref b 4))
(define (binding-sc b) (vector-ref b 5))
(define (binding-el b) (vector-ref b 6))
(define (binding-ec b) (vector-ref b 7))
(define (binding-fsl b) (vector-ref b 8))
(define (binding-fsc b) (vector-ref b 9))
(define (binding-fel b) (vector-ref b 10))
(define (binding-fec b) (vector-ref b 11))
(define (binding-signature b) (vector-ref b 12))
(define (binding-min-arity b) (vector-ref b 13))
(define (binding-max-arity b) (vector-ref b 14))
(define (binding-doc b) (vector-ref b 15))
(define (binding-scope-id b) (vector-ref b 16))
(define (binding-top? b) (vector-ref b 17))
(define (binding-exported? b) (vector-ref b 18))
(define (binding-children b) (vector-ref b 19))
(define (set-binding-children! b ch) (vector-set! b 19 ch))
(define (set-binding-exported! b v) (vector-set! b 18 v))

;; Reference accessors
(define (make-ref name sl sc el ec target-id scope-env)
  (vector 'ref name sl sc el ec target-id scope-env))
(define (ref-name r) (vector-ref r 1))
(define (ref-sl r) (vector-ref r 2))
(define (ref-sc r) (vector-ref r 3))
(define (ref-el r) (vector-ref r 4))
(define (ref-ec r) (vector-ref r 5))
(define (ref-target-id r) (vector-ref r 6))
(define (ref-scope-env r) (vector-ref r 7))

;; Import accessors
(define (make-import mod-parts prefix sl sc el ec)
  (vector 'import mod-parts prefix sl sc el ec))
(define (import-mod-parts im) (vector-ref im 1))
(define (import-prefix im) (vector-ref im 2))
(define (import-sl im) (vector-ref im 3))
(define (import-sc im) (vector-ref im 4))
(define (import-el im) (vector-ref im 5))
(define (import-ec im) (vector-ref im 6))

;; Call accessors
(define (make-call callee-name sl sc el ec arg-nodes)
  (vector 'call callee-name sl sc el ec arg-nodes))
(define (call-callee-name c) (vector-ref c 1))
(define (call-sl c) (vector-ref c 2))
(define (call-sc c) (vector-ref c 3))
(define (call-el c) (vector-ref c 4))
(define (call-ec c) (vector-ref c 5))
(define (call-arg-nodes c) (vector-ref c 6))

(define (pos<=? l1 c1 l2 c2)
  (or (< l1 l2) (and (= l1 l2) (<= c1 c2))))

(define (pos-in-range? line col sl sc el ec)
  (and (pos<=? sl sc line col)
       (pos<=? line col el ec)))

(define (format-module-name parts)
  (if (and (list? parts) (pair? parts))
      (string-append "(" (string-join parts " ") ")")
      "(anonymous)"))

;; ============================================================================
;; Preceding Comment Docstring Extractor
;; ============================================================================

;; Helper: split source into lines (matching parser.scm line numbering)
(define (split-source-lines text)
  (let ((n (string-length text)))
    (let loop ((i 0) (start 0) (acc '()))
      (cond
        ((>= i n)
         (list->vector (reverse (cons (substring text start n) acc))))
        ((char=? (string-ref text i) #\newline)
         (loop (+ i 1) (+ i 1) (cons (substring text start i) acc)))
        ((char=? (string-ref text i) #\return)
         (let ((next (if (and (< (+ i 1) n) (char=? (string-ref text (+ i 1)) #\newline))
                         (+ i 2)
                         (+ i 1))))
           (loop next next (cons (substring text start i) acc))))
        (else
         (loop (+ i 1) start acc))))))

(define (full-line-comment? lines-vec comment)
  (let ((ln (comment-sl comment)))
    (if (and (>= ln 0) (< ln (vector-length lines-vec)))
        (let* ((line-str (vector-ref lines-vec ln))
               (n (string-length line-str)))
          (let loop ((i 0))
            (cond
              ((>= i n) #f)
              ((char=? (string-ref line-str i) #\;) #t)
              ((or (char=? (string-ref line-str i) #\space)
                   (char=? (string-ref line-str i) #\tab))
               (loop (+ i 1)))
              (else #f))))
        #f)))

(define (build-comment-line-map source comments)
  (let ((ht (make-hash-table 64))
        (lines-vec (split-source-lines source)))
    (for-each
     (lambda (c)
       (when (and (eq? (comment-kind c) 'line)
                  (full-line-comment? lines-vec c))
         ;; Only attach genuine full-line comments (whitespace before ';')
         (hashv-set! ht (comment-sl c) (comment-text c))))
     comments)
    ht))

(define (strip-comment-prefix text)
  (let* ((n (string-length text)))
    (let loop ((i 0))
      (if (and (< i n) (char=? (string-ref text i) #\;))
          (loop (+ i 1))
          (let ((rest (substring text i)))
            (if (and (> (string-length rest) 0) (char=? (string-ref rest 0) #\space))
                (substring rest 1)
                rest))))))

(define (extract-preceding-doc comment-map line)
  (let loop ((ln (- line 1)) (acc '()))
    (let ((txt (if (>= ln 0) (hashv-ref comment-map ln #f) #f)))
      (if txt
          (let ((stripped (strip-comment-prefix txt)))
            ;; Stop at decorative separator lines like "========"
            (if (and (>= (string-length stripped) 6)
                     (or (string-prefix? "====" stripped)
                         (string-prefix? "----" stripped)))
                (if (null? acc) #f (string-join acc "\n"))
                (loop (- ln 1) (cons stripped acc))))
          (if (null? acc) #f (string-join acc "\n"))))))

;; Extract Scheme procedure docstring if body has >= 2 forms and first is string
(define (extract-body-docstring body-nodes)
  (if (and (pair? body-nodes)
           (pair? (cdr body-nodes))
           (node-string? (car body-nodes)))
      (node-val (car body-nodes))
      #f))

;; Normalize Guile keyword token: accepts both `#:foo` (keyword) and Guile 1.8 `:foo` (symbol)
(define (node->norm-keyword n)
  (cond
    ((node-keyword? n) (node-val n))
    ((and (node-symbol? n)
          (> (string-length (node-val n)) 1)
          (char=? (string-ref (node-val n) 0) #\:))
     (string-append "#" (node-val n)))
    (else #f)))

;; ============================================================================
;; Formal Parameter List Parsing (standard + define*/lambda* optional/key/rest)
;; Returns (list param-entries sig-str min-arity max-arity)
;;   param-entries: list of (param-node . default-expr-or-#f)
;; ============================================================================

(define (parse-formals-list nodes extended?)
  (let ((params '())
        (parts '())
        (min-a 0)
        (max-a 0)
        (variadic? #f)
        (mode 'req)) ; 'req | 'opt | 'key | 'rest | 'after-dot
    (let loop ((xs nodes))
      (when (pair? xs)
        (let* ((n (car xs))
               (ext-kw (and extended?
                            (let ((k (node->norm-keyword n)))
                              (and k
                                   (or (string=? k "#:optional")
                                       (string=? k "#:key")
                                       (string=? k "#:rest")
                                       (string=? k "#:allow-other-keys"))
                                   k)))))
          (cond
            ((eq? (node-kind n) 'dot)
             (set! mode 'after-dot)
             (set! variadic? #t)
             (set! parts (cons "." parts))
             (loop (cdr xs)))
            (ext-kw
             (set! parts (cons ext-kw parts))
             (cond
               ((string=? ext-kw "#:optional") (set! mode 'opt))
               ((string=? ext-kw "#:key") (set! mode 'key) (set! variadic? #t))
               ((string=? ext-kw "#:rest") (set! mode 'rest) (set! variadic? #t))
               ((string=? ext-kw "#:allow-other-keys") (set! variadic? #t)))
             (loop (cdr xs)))
            ((node-symbol? n)
             (set! params (cons (cons n #f) params))
             (set! parts (cons (node-val n) parts))
             (cond
               ((eq? mode 'req)
                (set! min-a (+ min-a 1))
                (set! max-a (+ max-a 1)))
               ((eq? mode 'opt)
                (set! max-a (+ max-a 1))))
             (loop (cdr xs)))
            ((and extended? (node-list? n) (pair? (node-children n))
                  (node-symbol? (car (node-children n))))
             (let* ((nch (node-children n))
                    (p (car nch))
                    (def-expr (if (pair? (cdr nch)) (cadr nch) #f)))
               (set! params (cons (cons p def-expr) params))
               (set! parts (cons (string-append "[" (node-val p) "]") parts))
               (when (eq? mode 'opt)
                 (set! max-a (+ max-a 1))))
             (loop (cdr xs)))
            (else
             (loop (cdr xs)))))))
    (list (reverse params)
          (string-join (reverse parts) " ")
          min-a
          (if variadic? #f max-a))))

(define (extract-module-path-list node)
  (if (node-list? node)
      (let loop ((xs (node-children node)) (acc '()))
        (if (null? xs)
            (if (null? acc) #f (reverse acc))
            (let ((x (car xs)))
              (if (or (node-symbol? x) (eq? (node-kind x) 'number))
                  (loop (cdr xs) (cons (node-val x) acc))
                  #f))))
      #f))

;; ============================================================================
;; Main Document Analyzer
;; ============================================================================

;; workspace-resolver: optional (lambda (mod-parts) -> list-of-exported-symbol-names-or-#f)
(define (analyze-guile-document uri source workspace-resolver)
  (let* ((pr (parse-guile-source source))
         (forms (parse-result-forms pr))
         (comments (parse-result-comments pr))
         (comment-map (build-comment-line-map source comments))
         (diags (parse-result-diagnostics pr))
         (module-name #f)
         (imports '())
         (exports '())
         (export-set (make-hash-table 64))
         (export-aliases (make-hash-table 32))
         (bindings '())
         (binding-by-id (make-hash-table 128))
         (top-bindings (make-hash-table 128))
         (references '())
         (calls '())
         (imported-syms (make-hash-table 256))
         (next-id 1)
         (next-scope 1))

    (define (alloc-id!)
      (let ((id next-id))
        (set! next-id (+ next-id 1))
        id))

    (define (alloc-scope!)
      (let ((id next-scope))
        (set! next-scope (+ next-scope 1))
        id))

    (define (add-diag! sl sc el ec sev code msg)
      (set! diags (cons (make-diag sl sc el ec sev code msg) diags)))

    (define (register-binding! name kind name-node form-node sig mina maxa doc scope-id top? exported?)
      (let* ((id (alloc-id!))
             (b (make-binding
                 id name kind
                 (node-sl name-node) (node-sc name-node)
                 (node-el name-node) (node-ec name-node)
                 (node-sl form-node) (node-sc form-node)
                 (node-el form-node) (node-ec form-node)
                 sig mina maxa doc scope-id top? exported? '())))
        (set! bindings (cons b bindings))
        (hashv-set! binding-by-id id b)
        (when top?
          (hash-set! top-bindings name b))
        b))

    (define (record-ref! sym-node target-id env)
      (set! references
            (cons (make-ref (node-val sym-node)
                            (node-sl sym-node) (node-sc sym-node)
                            (node-el sym-node) (node-ec sym-node)
                            target-id env)
                  references)))

    (define (record-head-ref! head-node env)
      (let* ((nm (node-val head-node))
             (tid (or (lookup-env nm env)
                      (let ((imp (hash-ref imported-syms nm #f)))
                        (and imp (cons 'imported imp)))
                      'builtin)))
        (record-ref! head-node tid env)))

    (define (parse-select-list list-node)
      (if (node-list? list-node)
          (let loop ((xs (node-children list-node)) (acc '()))
            (if (null? xs)
                (reverse acc)
                (let ((en (car xs)))
                  (cond
                    ((node-symbol? en)
                     (let ((nm (node-val en)))
                       (loop (cdr xs) (cons (cons nm nm) acc))))
                    ((and (node-list? en) (pair? (node-children en)))
                     (let ((ech (node-children en)))
                       (cond
                         ((and (>= (length ech) 3)
                               (node-symbol? (car ech))
                               (eq? (node-kind (cadr ech)) 'dot)
                               (node-symbol? (caddr ech)))
                          (loop (cdr xs) (cons (cons (node-val (car ech))
                                                     (node-val (caddr ech)))
                                               acc)))
                         ((node-symbol? (car ech))
                          (let ((nm (node-val (car ech))))
                            (loop (cdr xs) (cons (cons nm nm) acc))))
                         (else (loop (cdr xs) acc)))))
                    (else (loop (cdr xs) acc))))))
          #f))

    (define (record-export-item! en)
      (cond
        ((node-symbol? en)
         (let ((nm (node-val en)))
           (set! exports (cons nm exports))
           (hash-set! export-set nm #t)))
        ((and (node-list? en) (pair? (node-children en)))
         (let ((ech (node-children en)))
           (cond
             ((and (>= (length ech) 3)
                   (node-symbol? (car ech))
                   (eq? (node-kind (cadr ech)) 'dot)
                   (node-symbol? (caddr ech)))
              (let ((orig (node-val (car ech)))
                    (alias (node-val (caddr ech))))
                (set! exports (cons alias exports))
                (hash-set! export-set alias #t)
                (hash-set! export-set orig #t)
                (hash-set! export-aliases alias orig)))
             ((node-symbol? (car ech))
              (let ((nm (node-val (car ech))))
                (set! exports (cons nm exports))
                (hash-set! export-set nm #t))))))))

    (define (parse-hide-set list-node)
      (if (node-list? list-node)
          (let ((ht (make-hash-table 16)))
            (for-each
             (lambda (n)
               (when (node-symbol? n)
                 (hash-set! ht (node-val n) #t)))
             (node-children list-node))
            ht)
          #f))

    (define (extract-renamer-prefix expr-node)
      ;; Recognize Guile 1.8 idiom: (symbol-prefix-proc 'pfx:)
      (if (and (node-list? expr-node) (>= (length (node-children expr-node)) 2))
          (let* ((ch (node-children expr-node))
                 (hd (car ch))
                 (arg (cadr ch)))
            (if (and (node-symbol? hd) (string=? (node-val hd) "symbol-prefix-proc"))
                (cond
                  ((and (eq? (node-kind arg) 'quote)
                        (pair? (node-children arg))
                        (node-symbol? (car (node-children arg))))
                   (node-val (car (node-children arg))))
                  ((and (node-list? arg) (>= (length (node-children arg)) 2)
                        (node-symbol? (car (node-children arg)))
                        (string=? (node-val (car (node-children arg))) "quote")
                        (node-symbol? (cadr (node-children arg))))
                   (node-val (cadr (node-children arg))))
                  (else #f))
                #f))
          #f))

    (define (record-import! mod-node prefix select-list hide-set)
      (let ((parts (extract-module-path-list mod-node)))
        (when parts
          (set! imports
                (cons (make-import parts prefix
                                   (node-sl mod-node) (node-sc mod-node)
                                   (node-el mod-node) (node-ec mod-node))
                      imports))
          (if select-list
              (for-each
               (lambda (pair-names)
                 (let* ((orig (car pair-names))
                        (alias (cdr pair-names))
                        (local-name (if prefix (string-append prefix alias) alias)))
                   (unless (and hide-set (hash-ref hide-set orig #f))
                     (hash-set! imported-syms local-name (cons parts orig)))))
               select-list)
              ;; Populate imported-syms from workspace or allowlisted Guile stdlib
              (let ((exps (cond ((or (eq? workspace-resolver 'skip-imports)
                                     (eq? workspace-resolver 'top-only))
                                 #f)
                                (workspace-resolver (workspace-resolver parts))
                                (else (lookup-guile-module-exports parts)))))
                (when (list? exps)
                  (for-each
                   (lambda (sym-name)
                     (unless (and hide-set (hash-ref hide-set sym-name #f))
                       (let ((local-name (if prefix (string-append prefix sym-name) sym-name)))
                         (hash-set! imported-syms local-name (cons parts sym-name)))))
                   exps)))))))

    (define (parse-use-spec! spec-node)
      ;; Handles: (a b) or ((a b) #:prefix p: #:select (...) #:hide (...) #:renamer ...)
      (when (node-list? spec-node)
        (let ((ch (node-children spec-node)))
          (cond
            ((null? ch) #f)
            ((node-list? (car ch))
             ;; Extended import spec: ((mod path) #:prefix foo: #:select (...) #:hide (...) #:renamer ...)
             (let ((mod-node (car ch))
                   (prefix #f)
                   (select-list #f)
                   (hide-set #f))
               (let loop ((rest (cdr ch)))
                 (when (and (pair? rest) (pair? (cdr rest)))
                   (let ((kw (node->norm-keyword (car rest))))
                     (cond
                       ((and kw (string=? kw "#:prefix") (node-symbol? (cadr rest)))
                        (set! prefix (node-val (cadr rest))))
                       ((and kw (string=? kw "#:select") (node-list? (cadr rest)))
                        (set! select-list (parse-select-list (cadr rest))))
                       ((and kw (string=? kw "#:hide") (node-list? (cadr rest)))
                        (set! hide-set (parse-hide-set (cadr rest))))
                       ((and kw (string=? kw "#:renamer"))
                        (let ((rp (extract-renamer-prefix (cadr rest))))
                          (when rp (set! prefix rp))))))
                   (loop (cddr rest))))
               (record-import! mod-node prefix select-list hide-set)))
            (else
             (record-import! spec-node #f #f #f))))))

    (define (parse-define-module! form)
      (let ((ch (node-children form)))
        (when (>= (length ch) 2)
          (let ((mname (extract-module-path-list (cadr ch))))
            (when mname
              (set! module-name mname)))
          (let loop ((xs (cddr ch)))
            (when (pair? xs)
              (let ((kw (node->norm-keyword (car xs))))
                (cond
                  ;; 0-argument define-module flags (must advance by 1, NOT 2!)
                  ((and kw (or (string=? kw "#:pure")
                               (string=? kw "#:no-backtrace")))
                   (loop (cdr xs)))
                  ((and kw (pair? (cdr xs)))
                   (let ((v (cadr xs)))
                     (cond
                       ((or (string=? kw "#:use-module")
                            (string=? kw "#:use-syntax"))
                        (parse-use-spec! v)
                        (loop (cddr xs)))
                       ((string=? kw "#:autoload")
                        (if (and (pair? (cddr xs)) (node-list? (caddr xs)))
                            (begin
                              (record-import! v #f (parse-select-list (caddr xs)) #f)
                              (loop (cdddr xs)))
                            (begin
                              (parse-use-spec! v)
                              (loop (cddr xs)))))
                       ((or (string=? kw "#:export")
                            (string=? kw "#:re-export")
                            (string=? kw "#:replace")
                            (string=? kw "#:re-export-and-replace")
                            (string=? kw "#:export-syntax")
                            (string=? kw "#:re-export-syntax"))
                        (when (node-list? v)
                          (for-each record-export-item! (node-children v)))
                        (loop (cddr xs)))
                       (else
                        (loop (cddr xs))))))
                  (else
                   (loop (cdr xs))))))))))

    ;; Helper: unwrap nested ((f a) b) curried define target to outermost name
    ;; Returns (list fn-node param-groups sig mina maxa is-fn?)
    ;;   param-groups: list of param-entry lists (outermost lambda first, so curried scopes stay separate)
    (define (extract-define-head head-node extended?)
      (cond
        ((node-symbol? head-node)
         (list head-node '() (node-val head-node) #f #f #f))
        ((and (node-list? head-node) (pair? (node-children head-node)))
         (let ((ch (node-children head-node)))
           (if (node-symbol? (car ch))
               (let* ((fn-node (car ch))
                      (parsed (parse-formals-list (cdr ch) extended?))
                      (pnodes (list-ref parsed 0))
                      (pstr   (list-ref parsed 1))
                      (mina   (list-ref parsed 2))
                      (maxa   (list-ref parsed 3))
                      (sig (if (> (string-length pstr) 0)
                               (string-append "(" (node-val fn-node) " " pstr ")")
                               (string-append "(" (node-val fn-node) ")"))))
                 (list fn-node (list pnodes) sig mina maxa #t))
               ;; Curried define: (define ((f x) y) ...)
               (let ((inner (extract-define-head (car ch) extended?)))
                 (if inner
                     (let* ((fn-node (list-ref inner 0))
                            (inner-groups (list-ref inner 1))
                            (parsed (parse-formals-list (cdr ch) extended?))
                            (outer-params (list-ref parsed 0)))
                       (list fn-node (append inner-groups (list outer-params))
                             (list-ref inner 2) (list-ref inner 3) (list-ref inner 4) #t))
                     #f)))))
        (else #f)))

    ;; Helper: inspect (define f (lambda/lambda* ...)) RHS for function metadata
    (define (inspect-rhs-lambda body)
      (and (= (length body) 1)
           (node-list? (car body))
           (pair? (node-children (car body)))
           (node-symbol? (car (node-children (car body))))
           (or (string=? (node-val (car (node-children (car body)))) "lambda")
               (string=? (node-val (car (node-children (car body)))) "lambda*"))
           (car body)))

    ;; Helper: register GOOPS define-class slot #:accessor / #:getter / #:setter procedures
    (define (register-class-slot-procs! form scope-id top?)
      (let ((ch (node-children form)))
        (when (>= (length ch) 3)
          (for-each
           (lambda (slot-spec)
             (when (and (node-list? slot-spec) (pair? (node-children slot-spec)))
               (let loop ((xs (cdr (node-children slot-spec))))
                 (when (and (pair? xs) (pair? (cdr xs)))
                   (let ((kw (node->norm-keyword (car xs)))
                         (v (cadr xs)))
                     (when (and kw (node-symbol? v))
                       (cond
                         ((or (string=? kw "#:accessor") (string=? kw "#:getter"))
                          (let ((nm (node-val v)))
                            (register-binding! nm 'function v form
                                               (string-append "(" nm " obj)") 1 1 #f
                                               scope-id top?
                                               (and top? (hash-ref export-set nm #f) #t))))
                         ((string=? kw "#:setter")
                          (let ((nm (node-val v)))
                            (register-binding! nm 'function v form
                                               (string-append "(" nm " obj val)") 2 2 #f
                                               scope-id top?
                                               (and top? (hash-ref export-set nm #f) #t)))))))
                   (loop (cddr xs))))))
           (cdddr ch)))))

    ;; Helper: register SRFI-9 define-record-type / define-immutable-record-type bindings
    (define (register-record-type-bindings! form scope-id top?)
      (let ((ch (node-children form))
            (added '()))
        (when (>= (length ch) 4)
          (let ((rname (list-ref ch 1))
                (ctor  (list-ref ch 2))
                (pred  (list-ref ch 3))
                (doc   (extract-preceding-doc comment-map (node-sl form))))
            (define (reg! nm kind nnode sig mina maxa d)
              (let ((b (register-binding! nm kind nnode form sig mina maxa d
                                          scope-id top?
                                          (and top? (hash-ref export-set nm #f) #t))))
                (set! added (cons b added))))
            (when (node-symbol? rname)
              (reg! (node-val rname) 'record rname (node-val rname) #f #f doc))
            (when (and (node-list? ctor) (pair? (node-children ctor)) (node-symbol? (car (node-children ctor))))
              (let* ((cn (car (node-children ctor)))
                     (nargs (- (length (node-children ctor)) 1)))
                (reg! (node-val cn) 'function cn
                      (string-append "(" (node-val cn) " ...)") nargs nargs doc)))
            (when (node-symbol? pred)
              (reg! (node-val pred) 'function pred
                    (string-append "(" (node-val pred) " obj)") 1 1 doc))
            (for-each
             (lambda (fspec)
               (when (node-list? fspec)
                 (let ((fch (node-children fspec)))
                   (when (and (>= (length fch) 2) (node-symbol? (cadr fch)))
                     (let ((acc (cadr fch)))
                       (reg! (node-val acc) 'function acc
                             (string-append "(" (node-val acc) " rec)") 1 1 #f)))
                   (when (and (>= (length fch) 3) (node-symbol? (caddr fch)))
                     (let ((mod (caddr fch)))
                       (reg! (node-val mod) 'function mod
                             (string-append "(" (node-val mod) " rec val)") 2 2 #f))))))
             (list-tail ch 4))))
        (reverse added)))

    ;; Pass 1: Collect module metadata, imports, exports, and top-level bindings (supports mutual recursion)
    (define (collect-top-level-binding! form)
      (when (and (node-list? form) (pair? (node-children form)))
        (let* ((ch (node-children form))
               (head (car ch)))
          (when (node-symbol? head)
            (let ((hname (node-val head)))
              (cond
                ((string=? hname "define-module")
                 (parse-define-module! form))
                ((or (string=? hname "use-modules") (string=? hname "use-syntax"))
                 (for-each parse-use-spec! (cdr ch)))
                ((or (string=? hname "export")
                     (string=? hname "re-export")
                     (string=? hname "export-syntax")
                     (string=? hname "re-export-syntax"))
                 (for-each record-export-item! (cdr ch)))
                ((string=? hname "begin")
                 (for-each collect-top-level-binding! (cdr ch)))
                ((string=? hname "eval-when")
                 (when (>= (length ch) 3)
                   (for-each collect-top-level-binding! (cddr ch))))
                ((string=? hname "cond-expand")
                 (for-each
                  (lambda (clause)
                    (when (and (node-list? clause) (pair? (node-children clause)))
                      (for-each collect-top-level-binding! (cdr (node-children clause)))))
                  (cdr ch)))
                ((string=? hname "define-values")
                 (when (>= (length ch) 3)
                   (let* ((fnode (cadr ch))
                          (pnodes (cond
                                    ((node-list? fnode)
                                     (map car (list-ref (parse-formals-list (node-children fnode) #f) 0)))
                                    ((node-symbol? fnode) (list fnode))
                                    (else '())))
                          (doc (extract-preceding-doc comment-map (node-sl form))))
                     (for-each
                      (lambda (pn)
                        (let ((nm (node-val pn)))
                          (register-binding! nm 'variable pn form nm #f #f doc 0 #t
                                             (and (hash-ref export-set nm #f) #t))))
                      pnodes))))
                ((or (string=? hname "define")
                     (string=? hname "define*")
                     (string=? hname "define-public")
                     (string=? hname "define*-public")
                     (string=? hname "define-once"))
                 (when (>= (length ch) 2)
                   (let* ((ext? (or (string=? hname "define*") (string=? hname "define*-public")))
                          (pub? (or (string=? hname "define-public") (string=? hname "define*-public")))
                          (info (extract-define-head (cadr ch) ext?)))
                     (when info
                       (let* ((nnode (list-ref info 0))
                              (name (node-val nnode))
                              (is-fn? (list-ref info 5))
                              (body (cddr ch))
                              (rhs-lam (and (not is-fn?) (inspect-rhs-lambda body)))
                              (lam-sig (and rhs-lam (>= (length (node-children rhs-lam)) 2)
                                            (let* ((lch (node-children rhs-lam))
                                                   (lformals (cadr lch))
                                                   (lext? (string=? (node-val (car lch)) "lambda*")))
                                              (cond
                                                ((node-list? lformals)
                                                 (parse-formals-list (node-children lformals) lext?))
                                                ((node-symbol? lformals)
                                                 (list (list (cons lformals #f))
                                                       (string-append ". " (node-val lformals)) 0 #f))
                                                (else #f)))))
                              (kind (if (or is-fn? rhs-lam) 'function 'variable))
                              (sig (cond
                                     (is-fn? (list-ref info 2))
                                     (lam-sig
                                      (let ((pstr (list-ref lam-sig 1)))
                                        (if (> (string-length pstr) 0)
                                            (string-append "(" name " " pstr ")")
                                            (string-append "(" name ")"))))
                                     (else name)))
                              (mina (cond (is-fn? (list-ref info 3))
                                          (lam-sig (list-ref lam-sig 2))
                                          (else #f)))
                              (maxa (cond (is-fn? (list-ref info 4))
                                          (lam-sig (list-ref lam-sig 3))
                                          (else #f)))
                              (doc (or (and is-fn? (extract-body-docstring body))
                                       (and rhs-lam (>= (length (node-children rhs-lam)) 3)
                                            (extract-body-docstring (cddr (node-children rhs-lam))))
                                       (extract-preceding-doc comment-map (node-sl form))))
                              (exp? (or pub? (and (hash-ref export-set name #f) #t))))
                         (when pub?
                           (set! exports (cons name exports))
                           (hash-set! export-set name #t))
                         (register-binding! name kind nnode form sig mina maxa doc 0 #t exp?))))))
                ((or (string=? hname "define-macro")
                     (string=? hname "defmacro")
                     (string=? hname "defmacro*")
                     (string=? hname "defmacro-public"))
                 (when (>= (length ch) 2)
                   (let* ((is-dm? (string=? hname "define-macro"))
                          (pub? (string=? hname "defmacro-public"))
                          (nnode (if is-dm?
                                     (if (node-list? (cadr ch))
                                         (and (pair? (node-children (cadr ch))) (car (node-children (cadr ch))))
                                         (cadr ch))
                                     (cadr ch))))
                     (when (and nnode (node-symbol? nnode))
                       (let ((nm (node-val nnode))
                             (doc (extract-preceding-doc comment-map (node-sl form))))
                         (when pub?
                           (set! exports (cons nm exports))
                           (hash-set! export-set nm #t))
                         (register-binding! nm 'macro nnode form
                                            (string-append "(" nm " ...)")
                                            0 #f doc 0 #t
                                            (or pub? (and (hash-ref export-set nm #f) #t))))))))
                ((or (string=? hname "define-syntax") (string=? hname "define-syntax-rule"))
                 (when (>= (length ch) 2)
                   (let ((nnode (if (and (string=? hname "define-syntax-rule") (node-list? (cadr ch)))
                                    (and (pair? (node-children (cadr ch))) (car (node-children (cadr ch))))
                                    (cadr ch))))
                     (when (and nnode (node-symbol? nnode))
                       (let ((nm (node-val nnode))
                             (doc (extract-preceding-doc comment-map (node-sl form))))
                         (register-binding! nm 'macro nnode form
                                            (string-append "(" nm " ...)")
                                            0 #f doc 0 #t (and (hash-ref export-set nm #f) #t)))))))
                ((or (string=? hname "define-record-type")
                     (string=? hname "define-immutable-record-type"))
                 (register-record-type-bindings! form 0 #t))
                ((string=? hname "define-condition-type")
                 ;; (define-condition-type &name super pred (field acc) ...)
                 (when (>= (length ch) 4)
                   (let ((cname (list-ref ch 1))
                         (pred  (list-ref ch 3))
                         (doc   (extract-preceding-doc comment-map (node-sl form))))
                     (when (node-symbol? cname)
                       (register-binding! (node-val cname) 'record cname form (node-val cname) #f #f doc 0 #t
                                          (and (hash-ref export-set (node-val cname) #f) #t)))
                     (when (node-symbol? pred)
                       (register-binding! (node-val pred) 'function pred form
                                          (string-append "(" (node-val pred) " obj)") 1 1 doc 0 #t
                                          (and (hash-ref export-set (node-val pred) #f) #t)))
                     (for-each
                      (lambda (fspec)
                        (when (and (node-list? fspec) (>= (length (node-children fspec)) 2)
                                   (node-symbol? (cadr (node-children fspec))))
                          (let ((acc (cadr (node-children fspec))))
                            (register-binding! (node-val acc) 'function acc form
                                               (string-append "(" (node-val acc) " cond)") 1 1 #f 0 #t
                                               (and (hash-ref export-set (node-val acc) #f) #t)))))
                      (list-tail ch 4)))))
                ((or (string=? hname "define-class")
                     (string=? hname "define-generic")
                     (string=? hname "define-accessor"))
                 (when (and (>= (length ch) 2) (node-symbol? (cadr ch)))
                   (let* ((nnode (cadr ch))
                          (nm (node-val nnode))
                          (doc (extract-preceding-doc comment-map (node-sl form))))
                     (register-binding! nm
                                        (if (string=? hname "define-class") 'class 'function)
                                        nnode form nm 0 #f doc 0 #t
                                        (and (hash-ref export-set nm #f) #t))))
                 (when (string=? hname "define-class")
                   (register-class-slot-procs! form 0 #t)))
                ((string=? hname "define-method")
                 (when (and (>= (length ch) 2) (node-list? (cadr ch)) (pair? (node-children (cadr ch))))
                   (let ((mn (car (node-children (cadr ch)))))
                     (when (and (node-symbol? mn) (not (hash-ref top-bindings (node-val mn) #f)))
                       (register-binding! (node-val mn) 'function mn form
                                          (string-append "(" (node-val mn) " ...)") 0 #f
                                          (extract-preceding-doc comment-map (node-sl form)) 0 #t
                                          (and (hash-ref export-set (node-val mn) #f) #t))))))))))))

    (define (lookup-env name env)
      (let ((p (assoc name env)))
        (if p (cdr p) #f)))

    ;; Register a list of (param-node . default-expr-or-#f) entries into a scope,
    ;; analyzing each default expression in the preceding env and checking duplicates.
    (define (bind-param-entries! entries form-node scope-id env seen-opt)
      (let ((seen (or seen-opt (make-hash-table 16))))
        (let loop ((xs entries) (cur-env env))
          (if (null? xs)
              cur-env
              (let* ((entry (car xs))
                     (pn (if (pair? entry) (car entry) entry))
                     (def-expr (if (pair? entry) (cdr entry) #f))
                     (nm (node-val pn)))
                (when def-expr
                  (analyze-expr! def-expr cur-env #f))
                (when (and (not (string=? nm "_")) (hash-ref seen nm #f))
                  (add-diag! (node-sl pn) (node-sc pn) (node-el pn) (node-ec pn)
                             2 "W0001"
                             (string-append "Duplicate parameter name '" nm "'")))
                (hash-set! seen nm #t)
                (let ((b (register-binding! nm 'parameter pn form-node nm #f #f #f scope-id #f #f)))
                  (record-ref! pn (binding-id b) cur-env)
                  (loop (cdr xs) (cons (cons nm (binding-id b)) cur-env))))))))

    (define (bind-params! pnodes form-node scope-id env)
      (bind-param-entries! pnodes form-node scope-id env #f))

    ;; Analyze a body sequence supporting internal `define`s (including spliced `(begin (define ...))`)
    (define (analyze-body! body-nodes parent-binding env scope-form-opt)
      (let ((scope-id (alloc-scope!))
            (internal-bindings '())
            (seen-defs (make-hash-table 16))
            (cur-env env))
        (define (reg-internal! nm kind nnode stmt sig mina maxa doc)
          (when (and (not (string=? nm "_")) (hash-ref seen-defs nm #f))
            (add-diag! (node-sl nnode) (node-sc nnode) (node-el nnode) (node-ec nnode)
                       2 "W0001"
                       (string-append "Duplicate internal definition '" nm "'")))
          (hash-set! seen-defs nm #t)
          (let ((b (register-binding! nm kind nnode stmt
                                      sig mina maxa doc scope-id #f #f)))
            (set! internal-bindings (cons b internal-bindings))
            (set! cur-env (cons (cons nm (binding-id b)) cur-env))
            b))
        (define (prescan-stmt! stmt)
          (when (and (node-list? stmt) (pair? (node-children stmt))
                     (node-symbol? (car (node-children stmt))))
            (let* ((sch (node-children stmt))
                   (h (node-val (car sch))))
              (cond
                ((string=? h "begin")
                 (for-each prescan-stmt! (cdr sch)))
                ((or (string=? h "define") (string=? h "define*"))
                 (when (>= (length sch) 2)
                   (let ((info (extract-define-head (cadr sch) (string=? h "define*"))))
                     (when info
                       (let* ((nnode (list-ref info 0))
                              (name (node-val nnode))
                              (is-fn? (list-ref info 5))
                              (body (cddr sch))
                              (rhs-lam (and (not is-fn?) (inspect-rhs-lambda body)))
                              (lam-sig (and rhs-lam (>= (length (node-children rhs-lam)) 2)
                                            (let* ((lch (node-children rhs-lam))
                                                   (lformals (cadr lch))
                                                   (lext? (string=? (node-val (car lch)) "lambda*")))
                                              (cond
                                                ((node-list? lformals)
                                                 (parse-formals-list (node-children lformals) lext?))
                                                ((node-symbol? lformals)
                                                 (list (list (cons lformals #f))
                                                       (string-append ". " (node-val lformals)) 0 #f))
                                                (else #f)))))
                              (kind (if (or is-fn? rhs-lam) 'function 'variable))
                              (sig (cond
                                     (is-fn? (list-ref info 2))
                                     (lam-sig
                                      (let ((pstr (list-ref lam-sig 1)))
                                        (if (> (string-length pstr) 0)
                                            (string-append "(" name " " pstr ")")
                                            (string-append "(" name ")"))))
                                     (else name)))
                              (mina (cond (is-fn? (list-ref info 3))
                                          (lam-sig (list-ref lam-sig 2))
                                          (else #f)))
                              (maxa (cond (is-fn? (list-ref info 4))
                                          (lam-sig (list-ref lam-sig 3))
                                          (else #f)))
                              (doc (or (and is-fn? (extract-body-docstring body))
                                       (and rhs-lam (>= (length (node-children rhs-lam)) 3)
                                            (extract-body-docstring (cddr (node-children rhs-lam))))
                                       (extract-preceding-doc comment-map (node-sl stmt)))))
                         (reg-internal! name kind nnode stmt sig mina maxa doc))))))
                ((string=? h "define-values")
                 (when (>= (length sch) 3)
                   (let* ((fnode (cadr sch))
                          (pnodes (cond
                                    ((node-list? fnode)
                                     (map car (list-ref (parse-formals-list (node-children fnode) #f) 0)))
                                    ((node-symbol? fnode) (list fnode))
                                    (else '()))))
                     (for-each
                      (lambda (pn)
                        (reg-internal! (node-val pn) 'variable pn stmt (node-val pn) #f #f #f))
                      pnodes))))
                ((or (string=? h "define-macro") (string=? h "defmacro") (string=? h "defmacro*")
                     (string=? h "define-syntax") (string=? h "define-syntax-rule"))
                 (when (>= (length sch) 2)
                   (let ((nnode (if (and (or (string=? h "define-macro") (string=? h "define-syntax-rule"))
                                         (node-list? (cadr sch))
                                         (pair? (node-children (cadr sch))))
                                    (car (node-children (cadr sch)))
                                    (cadr sch))))
                     (when (and nnode (node-symbol? nnode))
                       (reg-internal! (node-val nnode) 'macro nnode stmt
                                      (string-append "(" (node-val nnode) " ...)") 0 #f #f)))))
                ((or (string=? h "define-record-type") (string=? h "define-immutable-record-type"))
                 (for-each
                  (lambda (b)
                    (set! internal-bindings (cons b internal-bindings))
                    (set! cur-env (cons (cons (binding-name b) (binding-id b)) cur-env)))
                  (register-record-type-bindings! stmt scope-id #f)))))))
        (for-each prescan-stmt! body-nodes)
        (when (and parent-binding (pair? internal-bindings))
          (set-binding-children! parent-binding
                                 (append (binding-children parent-binding)
                                         (reverse internal-bindings))))
        (for-each (lambda (stmt) (analyze-expr! stmt cur-env #f)) body-nodes)))

    ;; Analyze quasiquoted datum (handles ',expr, nested ``, and list-form unquote/quasiquote)
    (define (analyze-quasiquote! node env depth)
      (let ((k (node-kind node)))
        (cond
          ((or (eq? k 'unquote) (eq? k 'unquote-splicing))
           (for-each
            (lambda (ch)
              (if (<= depth 1)
                  (analyze-expr! ch env #f)
                  (analyze-quasiquote! ch env (- depth 1))))
            (node-children node)))
          ((eq? k 'quasiquote)
           (for-each (lambda (ch) (analyze-quasiquote! ch env (+ depth 1)))
                     (node-children node)))
          ((eq? k 'quote)
           ;; In Scheme, unquote inside quoted datum inside quasiquote IS evaluated (e.g. `(list ',x))
           (for-each (lambda (ch) (analyze-quasiquote! ch env depth))
                     (node-children node)))
          ((eq? k 'list)
           (let ((ch (node-children node)))
             (if (and (pair? ch) (node-symbol? (car ch)))
                 (let ((hn (node-val (car ch))))
                   (cond
                     ((or (string=? hn "unquote") (string=? hn "unquote-splicing"))
                      (for-each
                       (lambda (arg)
                         (if (<= depth 1)
                             (analyze-expr! arg env #f)
                             (analyze-quasiquote! arg env (- depth 1))))
                       (cdr ch)))
                     ((string=? hn "quasiquote")
                      (for-each (lambda (arg) (analyze-quasiquote! arg env (+ depth 1)))
                                (cdr ch)))
                     (else
                      (for-each (lambda (x) (analyze-quasiquote! x env depth)) ch))))
                 (for-each (lambda (x) (analyze-quasiquote! x env depth)) ch))))
          ((eq? k 'vector)
           (for-each (lambda (ch) (analyze-quasiquote! ch env depth))
                     (node-children node)))
          (else #f))))

    ;; Analyze quasisyntax datum (#`... / (quasisyntax ...))
    (define (analyze-quasisyntax! node env depth)
      (let ((k (node-kind node)))
        (cond
          ((or (eq? k 'unsyntax) (eq? k 'unsyntax-splicing))
           (for-each
            (lambda (ch)
              (if (<= depth 1)
                  (analyze-expr! ch env #f)
                  (analyze-quasisyntax! ch env (- depth 1))))
            (node-children node)))
          ((eq? k 'quasisyntax)
           (for-each (lambda (ch) (analyze-quasisyntax! ch env (+ depth 1)))
                     (node-children node)))
          ((eq? k 'list)
           (let ((ch (node-children node)))
             (if (and (pair? ch) (node-symbol? (car ch)))
                 (let ((hn (node-val (car ch))))
                   (cond
                     ((or (string=? hn "unsyntax") (string=? hn "unsyntax-splicing"))
                      (for-each
                       (lambda (arg)
                         (if (<= depth 1)
                             (analyze-expr! arg env #f)
                             (analyze-quasisyntax! arg env (- depth 1))))
                       (cdr ch)))
                     ((string=? hn "quasisyntax")
                      (for-each (lambda (arg) (analyze-quasisyntax! arg env (+ depth 1)))
                                (cdr ch)))
                     (else
                      (for-each (lambda (x) (analyze-quasisyntax! x env depth)) ch))))
                 (for-each (lambda (x) (analyze-quasisyntax! x env depth)) ch))))
          ((or (eq? k 'vector) (eq? k 'quote))
           (for-each (lambda (ch) (analyze-quasisyntax! ch env depth))
                     (node-children node)))
          (else #f))))

    ;; Extract pattern variables from `(ice-9 match)` patterns
    (define (collect-match-qq-vars! pat-node form-node scope-id env depth)
      (let ((k (node-kind pat-node)))
        (cond
          ((or (eq? k 'unquote) (eq? k 'unquote-splicing))
           (let loop ((xs (node-children pat-node)) (e env))
             (if (null? xs)
                 e
                 (loop (cdr xs)
                       (if (<= depth 1)
                           (collect-match-pattern-vars! (car xs) form-node scope-id e)
                           (collect-match-qq-vars! (car xs) form-node scope-id e (- depth 1)))))))
          ((eq? k 'quasiquote)
           (let loop ((xs (node-children pat-node)) (e env))
             (if (null? xs)
                 e
                 (loop (cdr xs) (collect-match-qq-vars! (car xs) form-node scope-id e (+ depth 1))))))
          ((or (eq? k 'list) (eq? k 'vector) (eq? k 'quote))
           (let loop ((xs (node-children pat-node)) (e env))
             (if (null? xs)
                 e
                 (loop (cdr xs) (collect-match-qq-vars! (car xs) form-node scope-id e depth)))))
          (else env))))

    (define (collect-match-pattern-vars! pat-node form-node scope-id env)
      (let ((k (node-kind pat-node)))
        (cond
          ((eq? k 'symbol)
           (let ((nm (node-val pat-node)))
             (if (or (string=? nm "_") (string=? nm "...") (string=? nm "___")
                     (string=? nm "..1") (string=? nm "***") (string=? nm "else")
                     (string=? nm "and") (string=? nm "or") (string=? nm "not")
                     (string=? nm "?") (string=? nm "=") (string=? nm "$")
                     (string=? nm "quote") (string=? nm "quasiquote")
                     (string=? nm "get!") (string=? nm "set!"))
                 env
                 (let ((b (register-binding! nm 'variable pat-node form-node nm #f #f #f scope-id #f #f)))
                   (record-ref! pat-node (binding-id b) env)
                   (cons (cons nm (binding-id b)) env)))))
          ((eq? k 'quasiquote)
           (let loop ((xs (node-children pat-node)) (e env))
             (if (null? xs)
                 e
                 (loop (cdr xs) (collect-match-qq-vars! (car xs) form-node scope-id e 1)))))
          ((eq? k 'list)
           (let ((ch (node-children pat-node)))
             (if (and (pair? ch) (node-symbol? (car ch)))
                 (let ((hn (node-val (car ch)))
                       (rest (cdr ch)))
                   (cond
                     ((string=? hn "quote") env)
                     ((string=? hn "quasiquote")
                      (let loop ((xs rest) (e env))
                        (if (null? xs)
                            e
                            (loop (cdr xs) (collect-match-qq-vars! (car xs) form-node scope-id e 1)))))
                     ((or (string=? hn "?") (string=? hn "="))
                      ;; (? pred pat ...) or (= proc pat): pred/proc is an expression, NOT a pattern var!
                      (if (pair? rest)
                          (begin
                            (analyze-expr! (car rest) env #f)
                            (let loop ((xs (cdr rest)) (e env))
                              (if (null? xs)
                                  e
                                  (loop (cdr xs) (collect-match-pattern-vars! (car xs) form-node scope-id e)))))
                          env))
                     ((or (string=? hn "$") (string=? hn "struct") (string=? hn "@"))
                      ;; ($ <record> pat ...): <record> is a reference, NOT a newly bound var!
                      (if (pair? rest)
                          (begin
                            (analyze-expr! (car rest) env #f)
                            (let loop ((xs (cdr rest)) (e env))
                              (if (null? xs)
                                  e
                                  (loop (cdr xs) (collect-match-pattern-vars! (car xs) form-node scope-id e)))))
                          env))
                     ((or (string=? hn "and") (string=? hn "or") (string=? hn "not")
                          (string=? hn "get!") (string=? hn "set!"))
                      (let loop ((xs rest) (e env))
                        (if (null? xs)
                            e
                            (loop (cdr xs) (collect-match-pattern-vars! (car xs) form-node scope-id e)))))
                     (else
                      (let loop ((xs ch) (e env))
                        (if (null? xs)
                            e
                            (loop (cdr xs) (collect-match-pattern-vars! (car xs) form-node scope-id e)))))))
                 (let loop ((xs ch) (e env))
                   (if (null? xs)
                       e
                       (loop (cdr xs) (collect-match-pattern-vars! (car xs) form-node scope-id e)))))))
          ((eq? k 'vector)
           (let loop ((xs (node-children pat-node)) (e env))
             (if (null? xs)
                 e
                 (loop (cdr xs) (collect-match-pattern-vars! (car xs) form-node scope-id e)))))
          (else env))))

    (define (analyze-match-clauses! clauses env)
      (for-each
       (lambda (clause)
         (when (and (node-list? clause) (pair? (node-children clause)))
           (let* ((cch (node-children clause))
                  (sid (alloc-scope!))
                  (penv (collect-match-pattern-vars! (car cch) clause sid env))
                  (body (cdr cch)))
             ;; Recognize `(pat (=> fail) body ...)` failure continuation clause
             (if (and (pair? body)
                      (node-list? (car body))
                      (= (length (node-children (car body))) 2)
                      (node-symbol? (car (node-children (car body))))
                      (string=? (node-val (car (node-children (car body)))) "=>")
                      (node-symbol? (cadr (node-children (car body)))))
                 (let* ((fail-node (cadr (node-children (car body))))
                        (fb (register-binding! (node-val fail-node) 'function fail-node clause
                                               (string-append "(" (node-val fail-node) ")") 0 0 #f
                                               sid #f #f)))
                   (record-ref! fail-node (binding-id fb) penv)
                   (analyze-body! (cdr body) #f (cons (cons (node-val fail-node) (binding-id fb)) penv) clause))
                 (analyze-body! body #f penv clause)))))
       clauses))

    ;; Check arity of a call expression `(callee arg1 ...)`
    (define (check-call-arity! head-node arg-nodes target-id)
      (let ((nargs (length arg-nodes))
            (name (node-val head-node)))
        (cond
          ((integer? target-id)
           (let ((b (hashv-ref binding-by-id target-id #f)))
             (when (and b (eq? (binding-kind b) 'function))
               (let ((mina (binding-min-arity b))
                     (maxa (binding-max-arity b)))
                 (when (and mina (< nargs mina))
                   (add-diag! (node-sl head-node) (node-sc head-node)
                              (node-el head-node) (node-ec head-node)
                              2 "W0002"
                              (string-append "Too few arguments to '" name "': expected at least "
                                             (number->string mina) ", got " (number->string nargs))))
                 (when (and maxa (> nargs maxa))
                   (add-diag! (node-sl head-node) (node-sc head-node)
                              (node-el head-node) (node-ec head-node)
                              2 "W0002"
                              (string-append "Too many arguments to '" name "': expected at most "
                                             (number->string maxa) ", got " (number->string nargs))))))))
          ((and (not target-id) (not (hash-ref imported-syms name #f)))
           (let ((bi (lookup-builtin name)))
             (when (and bi (eq? (builtin-kind bi) 'function))
               (let ((mina (builtin-min-arity bi))
                     (maxa (builtin-max-arity bi)))
                 (when (and mina (< nargs mina))
                   (add-diag! (node-sl head-node) (node-sc head-node)
                              (node-el head-node) (node-ec head-node)
                              2 "W0002"
                              (string-append "Too few arguments to '" name "': expected at least "
                                             (number->string mina) ", got " (number->string nargs))))
                 (when (and maxa (> nargs maxa))
                   (add-diag! (node-sl head-node) (node-sc head-node)
                              (node-el head-node) (node-ec head-node)
                              2 "W0002"
                              (string-append "Too many arguments to '" name "': expected at most "
                                             (number->string maxa) ", got " (number->string nargs)))))))))))

    ;; Pass 2 helpers: record symbol references inside define-module / export / use-modules
    (define (analyze-export-ref-item! en env)
      (define (rec-sym! sn)
        (let* ((nm (node-val sn))
               (tid (lookup-env nm env)))
          (cond
            (tid (record-ref! sn tid env))
            ((hash-ref imported-syms nm #f)
             => (lambda (imp) (record-ref! sn (cons 'imported imp) env))))))
      (cond
        ((node-symbol? en) (rec-sym! en))
        ((and (node-list? en) (pair? (node-children en)))
         (let ((ech (node-children en)))
           (when (node-symbol? (car ech))
             (rec-sym! (car ech)))))))

    (define (analyze-select-refs! list-node mod-parts env)
      (when (node-list? list-node)
        (for-each
         (lambda (en)
           (cond
             ((node-symbol? en)
              (record-ref! en (cons 'imported (cons mod-parts (node-val en))) env))
             ((and (node-list? en) (pair? (node-children en))
                   (node-symbol? (car (node-children en))))
              (let ((orig-node (car (node-children en))))
                (record-ref! orig-node
                             (cons 'imported (cons mod-parts (node-val orig-node)))
                             env)))))
         (node-children list-node))))

    (define (analyze-use-spec-refs! spec-node env)
      (when (and (node-list? spec-node) (pair? (node-children spec-node)))
        (let ((ch (node-children spec-node)))
          (when (node-list? (car ch))
            (let ((mod-parts (extract-module-path-list (car ch))))
              (when mod-parts
                (let loop ((rest (cdr ch)))
                  (when (and (pair? rest) (pair? (cdr rest)))
                    (let ((kw (node->norm-keyword (car rest))))
                      (when (and kw (or (string=? kw "#:select") (string=? kw "#:hide")))
                        (analyze-select-refs! (cadr rest) mod-parts env)))
                    (loop (cddr rest))))))))))

    (define (analyze-define-module-refs! form env)
      (let ((ch (node-children form)))
        (when (>= (length ch) 2)
          (let loop ((xs (cddr ch)))
            (when (pair? xs)
              (let ((kw (node->norm-keyword (car xs))))
                (cond
                  ((and kw (or (string=? kw "#:pure") (string=? kw "#:no-backtrace")))
                   (loop (cdr xs)))
                  ((and kw (pair? (cdr xs)))
                   (let ((v (cadr xs)))
                     (cond
                       ((or (string=? kw "#:use-module") (string=? kw "#:use-syntax"))
                        (analyze-use-spec-refs! v env)
                        (loop (cddr xs)))
                       ((string=? kw "#:autoload")
                        (if (and (pair? (cddr xs)) (node-list? (caddr xs)))
                            (let ((mp (extract-module-path-list v)))
                              (when mp (analyze-select-refs! (caddr xs) mp env))
                              (loop (cdddr xs)))
                            (begin
                              (analyze-use-spec-refs! v env)
                              (loop (cddr xs)))))
                       ((or (string=? kw "#:export")
                            (string=? kw "#:re-export")
                            (string=? kw "#:replace")
                            (string=? kw "#:re-export-and-replace")
                            (string=? kw "#:export-syntax")
                            (string=? kw "#:re-export-syntax"))
                        (when (node-list? v)
                          (for-each (lambda (en) (analyze-export-ref-item! en env))
                                    (node-children v)))
                        (loop (cddr xs)))
                       (else (loop (cddr xs))))))
                  (else (loop (cdr xs))))))))))

    ;; Library / non-core special forms that users commonly shadow with local variables or helpers.
    ;; Core declaration/binding primitives (define, let, lambda, begin, if, cond, set!, quote, etc.)
    ;; are never shadowed by top-level pre-registered bindings so `(define (let x) x)` never breaks.
    (define (shadowable-library-form? name)
      (and (member name '("match" "match-let" "match-let*" "match-lambda" "match-lambda*"
                          "receive" "while" "when" "unless" "case" "do" "delay"
                          "and-let*" "let-values" "let*-values"
                          "let-optional" "let-optional*" "let-keywords" "let-keywords*"
                          "fluid-let" "with-fluids" "parameterize"
                          "cond-expand" "eval-when"))
           #t))

    (define (lexically-shadowed-non-macro? name env)
      (and (shadowable-library-form? name)
           (let ((tid (lookup-env name env)))
             (and tid
                  (let ((b (hashv-ref binding-by-id tid #f)))
                    (and b (not (eq? (binding-kind b) 'macro))))))))

    ;; Pass 2: Full expression traversal with lexical environments
    (define (analyze-expr! node env top-level?)
      (let ((k (node-kind node)))
        (cond
          ((eq? k 'symbol)
           (let* ((nm (node-val node))
                  (tid (lookup-env nm env)))
             (cond
               (tid (record-ref! node tid env))
               ((hash-ref imported-syms nm #f)
                => (lambda (imp) (record-ref! node (cons 'imported imp) env)))
               ((builtin-exists? nm)
                (record-ref! node 'builtin env))
               (else
                (record-ref! node #f env)
                (add-diag! (node-sl node) (node-sc node) (node-el node) (node-ec node)
                           2 "W0003"
                           (string-append "Unbound variable '" nm "'"))))))

          ((eq? k 'quasiquote)
           (for-each (lambda (ch) (analyze-quasiquote! ch env 1)) (node-children node)))

          ((eq? k 'quasisyntax)
           (for-each (lambda (ch) (analyze-quasisyntax! ch env 1)) (node-children node)))

          ((or (eq? k 'quote) (eq? k 'syntax) (eq? k 'vector)
               (eq? k 'number) (eq? k 'string) (eq? k 'char)
               (eq? k 'boolean) (eq? k 'keyword) (eq? k 'bytevector)
               (eq? k 'dot) (eq? k 'error) (eq? k 'atom))
           #f)

          ((eq? k 'list)
           (let ((ch (node-children node)))
             (when (pair? ch)
               (let ((head (car ch))
                     (args (cdr ch)))
                 (if (not (node-symbol? head))
                     (begin
                       (analyze-expr! head env #f)
                       (for-each (lambda (a) (analyze-expr! a env #f)) args))
                     (let ((hname (node-val head)))
                       (cond
                         ((lexically-shadowed-non-macro? hname env)
                          ;; Lexically bound variable/parameter/function shadows any special form
                          (let ((tid (lookup-env hname env)))
                            (set! calls
                                  (cons (make-call hname
                                                   (node-sl node) (node-sc node)
                                                   (node-el node) (node-ec node)
                                                   args)
                                        calls))
                            (analyze-expr! head env #f)
                            (check-call-arity! head args tid)
                            (for-each (lambda (a) (analyze-expr! a env #f)) args)))

                         ((or (string=? hname "quote") (string=? hname "syntax")
                              (string=? hname "syntax-rules"))
                          (record-head-ref! head env))

                         ((string=? hname "define-module")
                          (record-head-ref! head env)
                          (analyze-define-module-refs! node env))

                         ((or (string=? hname "use-modules") (string=? hname "use-syntax"))
                          (record-head-ref! head env)
                          (for-each (lambda (sp) (analyze-use-spec-refs! sp env)) args))

                         ((or (string=? hname "export") (string=? hname "re-export")
                              (string=? hname "export-syntax") (string=? hname "re-export-syntax"))
                          (record-head-ref! head env)
                          (for-each (lambda (en) (analyze-export-ref-item! en env)) args))

                         ((string=? hname "cond-expand")
                          (record-head-ref! head env)
                          (for-each
                           (lambda (clause)
                             (when (and (node-list? clause) (pair? (node-children clause)))
                               (for-each (lambda (e) (analyze-expr! e env top-level?))
                                         (cdr (node-children clause)))))
                           args))

                         ((string=? hname "eval-when")
                          (record-head-ref! head env)
                          (when (pair? args)
                            (for-each (lambda (e) (analyze-expr! e env top-level?)) (cdr args))))

                         ((or (string=? hname "define-record-type")
                              (string=? hname "define-immutable-record-type"))
                          (record-head-ref! head env)
                          (when (>= (length args) 3)
                            (let ((rec-sym (lambda (n)
                                             (when (node-symbol? n)
                                               (let ((tid (lookup-env (node-val n) env)))
                                                 (when tid (record-ref! n tid env)))))))
                              (rec-sym (list-ref args 0))
                              (let ((ctor (list-ref args 1)))
                                (when (and (node-list? ctor) (pair? (node-children ctor)))
                                  (rec-sym (car (node-children ctor)))))
                              (rec-sym (list-ref args 2))
                              (for-each
                               (lambda (fspec)
                                 (when (node-list? fspec)
                                   (let ((fch (node-children fspec)))
                                     (when (>= (length fch) 2) (rec-sym (cadr fch)))
                                     (when (>= (length fch) 3) (rec-sym (caddr fch))))))
                               (list-tail args 3)))))

                         ((string=? hname "define-condition-type")
                          (record-head-ref! head env)
                          (when (>= (length args) 3)
                            (let ((rec-sym (lambda (n)
                                             (when (node-symbol? n)
                                               (let ((tid (lookup-env (node-val n) env)))
                                                 (when tid (record-ref! n tid env)))))))
                              (rec-sym (list-ref args 0))
                              (analyze-expr! (list-ref args 1) env #f)
                              (rec-sym (list-ref args 2))
                              (for-each
                               (lambda (fspec)
                                 (when (and (node-list? fspec) (>= (length (node-children fspec)) 2))
                                   (rec-sym (cadr (node-children fspec)))))
                               (list-tail args 3)))))

                         ((string=? hname "define-values")
                          (record-head-ref! head env)
                          (when (>= (length args) 2)
                            (let* ((fnode (car args))
                                   (pnodes (cond
                                             ((node-list? fnode)
                                              (map car (list-ref (parse-formals-list (node-children fnode) #f) 0)))
                                             ((node-symbol? fnode) (list fnode))
                                             (else '()))))
                              (for-each
                               (lambda (pn)
                                 (let ((tid (lookup-env (node-val pn) env)))
                                   (when tid (record-ref! pn tid env))))
                               pnodes)
                              (for-each (lambda (e) (analyze-expr! e env #f)) (cdr args)))))

                         ((or (string=? hname "define-syntax") (string=? hname "define-syntax-rule"))
                          (record-head-ref! head env)
                          (when (pair? args)
                            (let ((nnode (cond
                                           ((node-symbol? (car args)) (car args))
                                           ((and (node-list? (car args)) (pair? (node-children (car args)))
                                                 (node-symbol? (car (node-children (car args)))))
                                            (car (node-children (car args))))
                                           (else #f))))
                              (when nnode
                                (let ((tid (lookup-env (node-val nnode) env)))
                                  (when tid (record-ref! nnode tid env)))))))

                         ((string=? hname "quasiquote")
                          (record-ref! head 'builtin env)
                          (for-each (lambda (a) (analyze-quasiquote! a env 1)) args))

                         ((string=? hname "quasisyntax")
                          (record-head-ref! head env)
                          (for-each (lambda (a) (analyze-quasisyntax! a env 1)) args))

                         ((or (string=? hname "define") (string=? hname "define*")
                              (string=? hname "define-public") (string=? hname "define*-public")
                              (string=? hname "define-once"))
                          (record-ref! head 'builtin env)
                          (when (>= (length args) 1)
                            (let* ((ext? (or (string=? hname "define*") (string=? hname "define*-public")))
                                   (info (extract-define-head (car args) ext?)))
                              (when info
                                (let* ((nnode (list-ref info 0))
                                       (param-groups (list-ref info 1))
                                       (is-fn? (list-ref info 5))
                                       (tid (lookup-env (node-val nnode) env))
                                       (b (and tid (hashv-ref binding-by-id tid #f))))
                                  (record-ref! nnode (or tid 'builtin) env)
                                  (if is-fn?
                                      (let loop-gs ((gs param-groups) (cur-env env))
                                        (if (null? gs)
                                            (analyze-body! (cdr args) b cur-env node)
                                            (let ((sid (alloc-scope!)))
                                              (loop-gs (cdr gs)
                                                       (bind-param-entries! (car gs) node sid cur-env #f)))))
                                      (for-each (lambda (a) (analyze-expr! a env #f)) (cdr args))))))))

                         ((or (string=? hname "define-macro")
                              (string=? hname "defmacro")
                              (string=? hname "defmacro*")
                              (string=? hname "defmacro-public"))
                          (record-ref! head 'builtin env)
                          (when (>= (length args) 2)
                            (let* ((is-dm? (string=? hname "define-macro"))
                                   (ext? (string=? hname "defmacro*"))
                                   (nnode (cond
                                            ((and is-dm? (node-list? (car args)) (pair? (node-children (car args)))
                                                  (node-symbol? (car (node-children (car args)))))
                                             (car (node-children (car args))))
                                            ((node-symbol? (car args)) (car args))
                                            (else #f))))
                              (when nnode
                                (let ((tid (lookup-env (node-val nnode) env)))
                                  (when tid (record-ref! nnode tid env))))
                              (if (and is-dm? (node-symbol? (car args)))
                                  ;; (define-macro name transformer-expr)
                                  (for-each (lambda (a) (analyze-expr! a env #f)) (cdr args))
                                  (let* ((entries (cond
                                                    ((and is-dm? (node-list? (car args)))
                                                     (let ((c (node-children (car args))))
                                                       (if (pair? c)
                                                           (list-ref (parse-formals-list (cdr c) #f) 0)
                                                           '())))
                                                    ((and (not is-dm?) (node-list? (cadr args)))
                                                     (list-ref (parse-formals-list (node-children (cadr args)) ext?) 0))
                                                    ((and (not is-dm?) (node-symbol? (cadr args)))
                                                     (list (cons (cadr args) #f)))
                                                    (else '())))
                                         (body (if is-dm? (cdr args) (cddr args)))
                                         (sid (alloc-scope!))
                                         (body-env (bind-param-entries! entries node sid env #f)))
                                    (analyze-body! body #f body-env node))))))

                         ((or (string=? hname "lambda") (string=? hname "lambda*"))
                          (record-ref! head 'builtin env)
                          (when (>= (length args) 1)
                            (let* ((ext? (string=? hname "lambda*"))
                                   (fnode (car args))
                                   (entries (cond
                                              ((node-list? fnode)
                                               (list-ref (parse-formals-list (node-children fnode) ext?) 0))
                                              ((node-symbol? fnode) (list (cons fnode #f)))
                                              (else '())))
                                   (sid (alloc-scope!))
                                   (body-env (bind-param-entries! entries node sid env #f)))
                              (analyze-body! (cdr args) #f body-env node))))

                         ((or (string=? hname "case-lambda") (string=? hname "case-lambda*"))
                          (record-ref! head 'builtin env)
                          (let ((ext? (string=? hname "case-lambda*")))
                            (for-each
                             (lambda (clause)
                               (when (and (node-list? clause) (pair? (node-children clause)))
                                 (let* ((cch (node-children clause))
                                        (fnode (car cch))
                                        (entries (cond
                                                   ((node-list? fnode)
                                                    (list-ref (parse-formals-list (node-children fnode) ext?) 0))
                                                   ((node-symbol? fnode) (list (cons fnode #f)))
                                                   (else '())))
                                        (sid (alloc-scope!))
                                        (benv (bind-param-entries! entries clause sid env #f)))
                                   (analyze-body! (cdr cch) #f benv clause))))
                             args)))

                         ((string=? hname "let")
                          (record-ref! head 'builtin env)
                          (when (pair? args)
                            (let* ((named? (node-symbol? (car args)))
                                   (loop-node (and named? (car args)))
                                   (blist-node (if named? (and (pair? (cdr args)) (cadr args)) (car args)))
                                   (body (if named? (if (pair? (cdr args)) (cddr args) '()) (cdr args)))
                                   (sid (alloc-scope!))
                                   (seen (make-hash-table 16))
                                   (new-env env))
                              ;; Analyze initializers in outer env
                              (when (and blist-node (node-list? blist-node))
                                (for-each
                                 (lambda (pair-node)
                                   (when (and (node-list? pair-node) (>= (length (node-children pair-node)) 2))
                                     (analyze-expr! (cadr (node-children pair-node)) env #f)))
                                 (node-children blist-node)))
                              ;; Bind loop name if named-let
                              (when loop-node
                                (let* ((nparams (if (and blist-node (node-list? blist-node))
                                                    (length (node-children blist-node))
                                                    0))
                                       (lb (register-binding! (node-val loop-node) 'function loop-node node
                                                              (string-append "(" (node-val loop-node) " ...)")
                                                              nparams nparams #f sid #f #f)))
                                  (record-ref! loop-node (binding-id lb) env)
                                  (set! new-env (cons (cons (node-val loop-node) (binding-id lb)) new-env))))
                              ;; Bind variables with enclosing `node` as form-node for body-wide completion
                              (when (and blist-node (node-list? blist-node))
                                (for-each
                                 (lambda (pair-node)
                                   (when (and (node-list? pair-node) (pair? (node-children pair-node))
                                              (node-symbol? (car (node-children pair-node))))
                                     (let* ((vn (car (node-children pair-node)))
                                            (nm (node-val vn)))
                                       (when (and (not (string=? nm "_")) (hash-ref seen nm #f))
                                         (add-diag! (node-sl vn) (node-sc vn) (node-el vn) (node-ec vn)
                                                    2 "W0001"
                                                    (string-append "Duplicate binding '" nm "' in let")))
                                       (hash-set! seen nm #t)
                                       (let ((b (register-binding! nm 'variable vn node nm #f #f #f sid #f #f)))
                                         (record-ref! vn (binding-id b) new-env)
                                         (set! new-env (cons (cons nm (binding-id b)) new-env))))))
                                 (node-children blist-node)))
                              (analyze-body! body #f new-env node))))

                         ((or (string=? hname "let*") (string=? hname "and-let*"))
                          (record-head-ref! head env)
                          (when (pair? args)
                            (let ((is-and-let*? (string=? hname "and-let*"))
                                  (blist-node (car args))
                                  (body (cdr args))
                                  (sid (alloc-scope!))
                                  (cur-env env))
                              (when (node-list? blist-node)
                                (for-each
                                 (lambda (pair-node)
                                   (if (and (node-list? pair-node) (pair? (node-children pair-node)))
                                       (let ((pch (node-children pair-node)))
                                         (if (and is-and-let*? (= (length pch) 1))
                                             (analyze-expr! (car pch) cur-env #f)
                                             (begin
                                               (when (>= (length pch) 2)
                                                 (analyze-expr! (cadr pch) cur-env #f))
                                               (when (node-symbol? (car pch))
                                                 (let* ((vn (car pch))
                                                        (nm (node-val vn))
                                                        (b (register-binding! nm 'variable vn node nm #f #f #f sid #f #f)))
                                                   (record-ref! vn (binding-id b) cur-env)
                                                   (set! cur-env (cons (cons nm (binding-id b)) cur-env)))))))
                                       (analyze-expr! pair-node cur-env #f)))
                                 (node-children blist-node)))
                              (analyze-body! body #f cur-env node))))

                         ((or (string=? hname "letrec") (string=? hname "letrec*"))
                          (record-ref! head 'builtin env)
                          (when (pair? args)
                            (let ((blist-node (car args))
                                  (body (cdr args))
                                  (sid (alloc-scope!))
                                  (seen (make-hash-table 16))
                                  (cur-env env))
                              (when (node-list? blist-node)
                                (for-each
                                 (lambda (pair-node)
                                   (when (and (node-list? pair-node) (pair? (node-children pair-node))
                                              (node-symbol? (car (node-children pair-node))))
                                     (let* ((vn (car (node-children pair-node)))
                                            (nm (node-val vn)))
                                       (when (and (not (string=? nm "_")) (hash-ref seen nm #f))
                                         (add-diag! (node-sl vn) (node-sc vn) (node-el vn) (node-ec vn)
                                                    2 "W0001"
                                                    (string-append "Duplicate binding '" nm "' in " hname)))
                                       (hash-set! seen nm #t)
                                       (let ((b (register-binding! nm 'variable vn node nm #f #f #f sid #f #f)))
                                         (record-ref! vn (binding-id b) cur-env)
                                         (set! cur-env (cons (cons nm (binding-id b)) cur-env))))))
                                 (node-children blist-node))
                                (for-each
                                 (lambda (pair-node)
                                   (when (and (node-list? pair-node) (>= (length (node-children pair-node)) 2))
                                     (analyze-expr! (cadr (node-children pair-node)) cur-env #f)))
                                 (node-children blist-node)))
                              (analyze-body! body #f cur-env node))))

                         ((or (string=? hname "let-syntax") (string=? hname "letrec-syntax"))
                          (record-head-ref! head env)
                          (when (pair? args)
                            (let ((rec? (string=? hname "letrec-syntax"))
                                  (blist-node (car args))
                                  (body (cdr args))
                                  (sid (alloc-scope!))
                                  (seen (make-hash-table 16))
                                  (cur-env env))
                              (when (node-list? blist-node)
                                (for-each
                                 (lambda (pair-node)
                                   (when (and (node-list? pair-node) (pair? (node-children pair-node))
                                              (node-symbol? (car (node-children pair-node))))
                                     (let* ((vn (car (node-children pair-node)))
                                            (nm (node-val vn)))
                                       (when (and (not (string=? nm "_")) (hash-ref seen nm #f))
                                         (add-diag! (node-sl vn) (node-sc vn) (node-el vn) (node-ec vn)
                                                    2 "W0001"
                                                    (string-append "Duplicate binding '" nm "' in " hname)))
                                       (hash-set! seen nm #t)
                                       (let ((b (register-binding! nm 'macro vn node
                                                                   (string-append "(" nm " ...)") 0 #f #f sid #f #f)))
                                         (record-ref! vn (binding-id b) cur-env)
                                         (set! cur-env (cons (cons nm (binding-id b)) cur-env))))))
                                 (node-children blist-node))
                                (for-each
                                 (lambda (pair-node)
                                   (when (and (node-list? pair-node) (>= (length (node-children pair-node)) 2))
                                     (analyze-expr! (cadr (node-children pair-node)) (if rec? cur-env env) #f)))
                                 (node-children blist-node)))
                              (analyze-body! body #f cur-env node))))

                         ((or (string=? hname "let-values") (string=? hname "let*-values"))
                          (record-head-ref! head env)
                          (when (pair? args)
                            (let ((seq? (string=? hname "let*-values"))
                                  (blist-node (car args))
                                  (body (cdr args))
                                  (sid (alloc-scope!))
                                  (shared-seen (make-hash-table 16))
                                  (cur-env env))
                              (when (node-list? blist-node)
                                (for-each
                                 (lambda (clause)
                                   (when (and (node-list? clause) (>= (length (node-children clause)) 2))
                                     (let ((vars-node (car (node-children clause)))
                                           (expr-node (cadr (node-children clause))))
                                       (analyze-expr! expr-node (if seq? cur-env env) #f)
                                       (let ((entries (cond
                                                        ((node-list? vars-node)
                                                         (list-ref (parse-formals-list (node-children vars-node) #f) 0))
                                                        ((node-symbol? vars-node) (list (cons vars-node #f)))
                                                        (else '()))))
                                         (set! cur-env (bind-param-entries! entries node sid cur-env
                                                                            (if seq? #f shared-seen)))))))
                                 (node-children blist-node)))
                              (analyze-body! body #f cur-env node))))

                         ((or (string=? hname "let-optional") (string=? hname "let-optional*"))
                          (record-head-ref! head env)
                          (when (>= (length args) 2)
                            (let ((seq? (string=? hname "let-optional*"))
                                  (rest-expr (car args))
                                  (blist-node (cadr args))
                                  (body (cddr args))
                                  (sid (alloc-scope!))
                                  (seen (make-hash-table 16))
                                  (cur-env env))
                              (analyze-expr! rest-expr env #f)
                              (when (node-list? blist-node)
                                (for-each
                                 (lambda (spec)
                                   (cond
                                     ((and (node-list? spec) (pair? (node-children spec)))
                                      (let ((sch (node-children spec)))
                                        (when (>= (length sch) 2)
                                          (analyze-expr! (cadr sch) (if seq? cur-env env) #f))
                                        (when (node-symbol? (car sch))
                                          (let* ((vn (car sch))
                                                 (nm (node-val vn)))
                                            (when (and (not seq?) (not (string=? nm "_")) (hash-ref seen nm #f))
                                              (add-diag! (node-sl vn) (node-sc vn) (node-el vn) (node-ec vn)
                                                         2 "W0001"
                                                         (string-append "Duplicate binding '" nm "' in " hname)))
                                            (hash-set! seen nm #t)
                                            (let ((b (register-binding! nm 'variable vn node nm #f #f #f sid #f #f)))
                                              (record-ref! vn (binding-id b) cur-env)
                                              (set! cur-env (cons (cons nm (binding-id b)) cur-env)))))))
                                     ((node-symbol? spec)
                                      (let* ((nm (node-val spec))
                                             (b (register-binding! nm 'variable spec node nm #f #f #f sid #f #f)))
                                        (record-ref! spec (binding-id b) cur-env)
                                        (set! cur-env (cons (cons nm (binding-id b)) cur-env))))))
                                 (node-children blist-node)))
                              (analyze-body! body #f cur-env node))))

                         ((or (string=? hname "let-keywords") (string=? hname "let-keywords*"))
                          (record-head-ref! head env)
                          (when (>= (length args) 3)
                            (let ((seq? (string=? hname "let-keywords*"))
                                  (rest-expr (car args))
                                  (allow-expr (cadr args))
                                  (blist-node (caddr args))
                                  (body (cdddr args))
                                  (sid (alloc-scope!))
                                  (seen (make-hash-table 16))
                                  (cur-env env))
                              (analyze-expr! rest-expr env #f)
                              (analyze-expr! allow-expr env #f)
                              (when (node-list? blist-node)
                                (for-each
                                 (lambda (spec)
                                   (cond
                                     ((and (node-list? spec) (pair? (node-children spec)))
                                      (let ((sch (node-children spec)))
                                        (when (>= (length sch) 2)
                                          (analyze-expr! (cadr sch) (if seq? cur-env env) #f))
                                        (when (node-symbol? (car sch))
                                          (let* ((vn (car sch))
                                                 (nm (node-val vn)))
                                            (when (and (not seq?) (not (string=? nm "_")) (hash-ref seen nm #f))
                                              (add-diag! (node-sl vn) (node-sc vn) (node-el vn) (node-ec vn)
                                                         2 "W0001"
                                                         (string-append "Duplicate binding '" nm "' in " hname)))
                                            (hash-set! seen nm #t)
                                            (let ((b (register-binding! nm 'variable vn node nm #f #f #f sid #f #f)))
                                              (record-ref! vn (binding-id b) cur-env)
                                              (set! cur-env (cons (cons nm (binding-id b)) cur-env)))))))
                                     ((node-symbol? spec)
                                      (let* ((nm (node-val spec))
                                             (b (register-binding! nm 'variable spec node nm #f #f #f sid #f #f)))
                                        (record-ref! spec (binding-id b) cur-env)
                                        (set! cur-env (cons (cons nm (binding-id b)) cur-env))))))
                                 (node-children blist-node)))
                              (analyze-body! body #f cur-env node))))

                         ((or (string=? hname "match-let") (string=? hname "match-let*"))
                          (record-head-ref! head env)
                          (when (pair? args)
                            (let* ((seq? (string=? hname "match-let*"))
                                   (named? (and (not seq?) (node-symbol? (car args))))
                                   (loop-node (and named? (car args)))
                                   (blist-node (if named? (and (pair? (cdr args)) (cadr args)) (car args)))
                                   (body (if named? (if (pair? (cdr args)) (cddr args) '()) (cdr args)))
                                   (sid (alloc-scope!))
                                   (cur-env env))
                              (when loop-node
                                (let* ((nparams (if (and blist-node (node-list? blist-node))
                                                    (length (node-children blist-node))
                                                    0))
                                       (lb (register-binding! (node-val loop-node) 'function loop-node node
                                                              (string-append "(" (node-val loop-node) " ...)")
                                                              nparams nparams #f sid #f #f)))
                                  (record-ref! loop-node (binding-id lb) env)
                                  (set! cur-env (cons (cons (node-val loop-node) (binding-id lb)) cur-env))))
                              (when (and blist-node (node-list? blist-node))
                                (for-each
                                 (lambda (clause)
                                   (when (and (node-list? clause) (>= (length (node-children clause)) 2))
                                     (let ((pat (car (node-children clause)))
                                           (expr (cadr (node-children clause))))
                                       (analyze-expr! expr (if seq? cur-env env) #f)
                                       (set! cur-env (collect-match-pattern-vars! pat node sid cur-env)))))
                                 (node-children blist-node)))
                              (analyze-body! body #f cur-env node))))

                         ((or (string=? hname "match-lambda") (string=? hname "match-lambda*"))
                          (record-head-ref! head env)
                          (analyze-match-clauses! args env))

                         ((string=? hname "receive")
                          (record-head-ref! head env)
                          (when (>= (length args) 2)
                            (let* ((fnode (car args))
                                   (expr-node (cadr args))
                                   (body (cddr args))
                                   (sid (alloc-scope!))
                                   (entries (cond
                                              ((node-list? fnode)
                                               (list-ref (parse-formals-list (node-children fnode) #f) 0))
                                              ((node-symbol? fnode) (list (cons fnode #f)))
                                              (else '()))))
                              (analyze-expr! expr-node env #f)
                              (let ((benv (bind-param-entries! entries node sid env #f)))
                                (analyze-body! body #f benv node)))))

                         ((string=? hname "do")
                          (record-ref! head 'builtin env)
                          (when (>= (length args) 2)
                            (let ((vlist (car args))
                                  (test-clause (cadr args))
                                  (body (cddr args))
                                  (sid (alloc-scope!))
                                  (seen (make-hash-table 16))
                                  (loop-env env))
                              (when (node-list? vlist)
                                (for-each
                                 (lambda (vspec)
                                   (when (and (node-list? vspec) (>= (length (node-children vspec)) 2))
                                     (analyze-expr! (cadr (node-children vspec)) env #f)
                                     (when (node-symbol? (car (node-children vspec)))
                                       (let* ((vn (car (node-children vspec)))
                                              (nm (node-val vn)))
                                         (when (and (not (string=? nm "_")) (hash-ref seen nm #f))
                                           (add-diag! (node-sl vn) (node-sc vn) (node-el vn) (node-ec vn)
                                                      2 "W0001"
                                                      (string-append "Duplicate binding '" nm "' in do")))
                                         (hash-set! seen nm #t)
                                         (let ((b (register-binding! nm 'variable vn node nm #f #f #f sid #f #f)))
                                           (record-ref! vn (binding-id b) loop-env)
                                           (set! loop-env (cons (cons nm (binding-id b)) loop-env)))))))
                                 (node-children vlist))
                                (for-each
                                 (lambda (vspec)
                                   (when (and (node-list? vspec) (>= (length (node-children vspec)) 3))
                                     (analyze-expr! (caddr (node-children vspec)) loop-env #f)))
                                 (node-children vlist)))
                              (when (node-list? test-clause)
                                (for-each (lambda (e) (analyze-expr! e loop-env #f))
                                          (node-children test-clause)))
                              (analyze-body! body #f loop-env node))))

                         ((string=? hname "cond")
                          (record-ref! head 'builtin env)
                          (for-each
                           (lambda (clause)
                             (when (and (node-list? clause) (pair? (node-children clause)))
                               (let ((cch (node-children clause)))
                                 (if (and (node-symbol? (car cch)) (string=? (node-val (car cch)) "else"))
                                     (begin
                                       (record-ref! (car cch) 'builtin env)
                                       (analyze-body! (cdr cch) #f env clause))
                                     (begin
                                       (analyze-expr! (car cch) env #f)
                                       (if (and (pair? (cdr cch)) (node-symbol? (cadr cch))
                                                (string=? (node-val (cadr cch)) "=>"))
                                           (begin
                                             (record-ref! (cadr cch) 'builtin env)
                                             (for-each (lambda (e) (analyze-expr! e env #f)) (cddr cch)))
                                           (analyze-body! (cdr cch) #f env clause)))))))
                           args))

                         ((string=? hname "case")
                          (record-ref! head 'builtin env)
                          (when (pair? args)
                            (analyze-expr! (car args) env #f)
                            (for-each
                             (lambda (clause)
                               (when (and (node-list? clause) (pair? (node-children clause)))
                                 (let ((cch (node-children clause)))
                                   (when (and (node-symbol? (car cch)) (string=? (node-val (car cch)) "else"))
                                     (record-ref! (car cch) 'builtin env))
                                   ;; Datums in `(car cch)` are implicitly quoted!
                                   (analyze-body! (cdr cch) #f env clause))))
                             (cdr args))))

                         ((string=? hname "match")
                          (record-head-ref! head env)
                          (when (pair? args)
                            (analyze-expr! (car args) env #f)
                            (analyze-match-clauses! (cdr args) env)))

                         ((or (string=? hname "when") (string=? hname "unless")
                              (string=? hname "while"))
                          (record-head-ref! head env)
                          (when (pair? args)
                            (analyze-expr! (car args) env #f)
                            (analyze-body! (cdr args) #f env node)))

                         ((or (string=? hname "set!") (string=? hname "if")
                              (string=? hname "and") (string=? hname "or")
                              (string=? hname "begin") (string=? hname "delay"))
                          (record-ref! head 'builtin env)
                          (for-each (lambda (a) (analyze-expr! a env #f)) args))

                         ((or (string=? hname "fluid-let") (string=? hname "with-fluids")
                              (string=? hname "parameterize"))
                          (record-head-ref! head env)
                          (when (pair? args)
                            (when (node-list? (car args))
                              (for-each
                               (lambda (pair-node)
                                 (when (node-list? pair-node)
                                   (for-each (lambda (e) (analyze-expr! e env #f))
                                             (node-children pair-node))))
                               (node-children (car args))))
                            (analyze-body! (cdr args) #f env node)))

                         ((string=? hname "define-class")
                          (record-head-ref! head env)
                          (when (and (pair? args) (node-symbol? (car args)))
                            (let ((tid (lookup-env (node-val (car args)) env)))
                              (when tid (record-ref! (car args) tid env))))
                          (when (and (>= (length args) 2) (node-list? (cadr args)))
                            (for-each (lambda (sup) (analyze-expr! sup env #f))
                                      (node-children (cadr args))))
                          (when (>= (length args) 3)
                            (for-each
                             (lambda (slot-spec)
                               (when (and (node-list? slot-spec) (pair? (node-children slot-spec)))
                                 (let loop ((xs (cdr (node-children slot-spec))))
                                   (when (and (pair? xs) (pair? (cdr xs)))
                                     (let ((kw (node->norm-keyword (car xs)))
                                           (v (cadr xs)))
                                       (cond
                                         ((and kw (or (string=? kw "#:init-value")
                                                      (string=? kw "#:init-form")
                                                      (string=? kw "#:init-thunk")))
                                          (analyze-expr! v env #f))
                                         ((and kw (or (string=? kw "#:accessor")
                                                      (string=? kw "#:getter")
                                                      (string=? kw "#:setter"))
                                               (node-symbol? v))
                                          (let ((tid (lookup-env (node-val v) env)))
                                            (when tid (record-ref! v tid env))))))
                                     (loop (cddr xs))))))
                             (cddr args))))

                         ((or (string=? hname "define-generic")
                              (string=? hname "define-accessor"))
                          (record-head-ref! head env)
                          (when (and (pair? args) (node-symbol? (car args)))
                            (let ((tid (lookup-env (node-val (car args)) env)))
                              (when tid (record-ref! (car args) tid env)))))

                         ((string=? hname "define-method")
                          (record-head-ref! head env)
                          (when (and (pair? args) (node-list? (car args)))
                            (let* ((sig-ch (node-children (car args)))
                                   (sid (alloc-scope!))
                                   (benv env))
                              (when (pair? sig-ch)
                                (when (node-symbol? (car sig-ch))
                                  (record-head-ref! (car sig-ch) env))
                                (for-each
                                 (lambda (p)
                                   (when (and (node-list? p) (>= (length (node-children p)) 2))
                                     (analyze-expr! (cadr (node-children p)) env #f))
                                   (let ((pnode (cond
                                                  ((node-symbol? p) p)
                                                  ((and (node-list? p) (pair? (node-children p))
                                                        (node-symbol? (car (node-children p))))
                                                   (car (node-children p)))
                                                  (else #f))))
                                     (when pnode
                                       (let ((b (register-binding! (node-val pnode) 'parameter pnode node
                                                                   (node-val pnode) #f #f #f sid #f #f)))
                                         (record-ref! pnode (binding-id b) benv)
                                         (set! benv (cons (cons (node-val pnode) (binding-id b)) benv))))))
                                 (cdr sig-ch)))
                              (analyze-body! (cdr args) #f benv node))))

                         ((or (string=? hname "@") (string=? hname "@@"))
                          ;; (@ (mod path) sym)
                          (record-ref! head 'builtin env))

                         (else
                          ;; Regular procedure/macro call
                          (let ((tid (lookup-env hname env)))
                            (set! calls
                                  (cons (make-call hname
                                                   (node-sl node) (node-sc node)
                                                   (node-el node) (node-ec node)
                                                   args)
                                        calls))
                            (analyze-expr! head env #f)
                            (check-call-arity! head args tid)
                            (for-each (lambda (a) (analyze-expr! a env #f)) args)))))))))))))

    (for-each collect-top-level-binding! forms)

    ;; Sync exported? flags for top-level bindings declared before/after `(export ...)`
    (hash-for-each
     (lambda (name b)
       (when (hash-ref export-set name #f)
         (set-binding-exported! b #t)))
     top-bindings)

    ;; Build base lexical env from top-level bindings (skip Pass 2 in 'top-only indexing mode)
    (unless (eq? workspace-resolver 'top-only)
      (let ((base-env
             (hash-fold (lambda (k b acc) (cons (cons k (binding-id b)) acc)) '() top-bindings)))
        (for-each (lambda (f) (analyze-expr! f base-env #t)) forms)))

    (vector 'analysis
            uri
            source
            pr
            module-name
            (reverse imports)
            (reverse exports)
            (reverse bindings)
            binding-by-id
            top-bindings
            (reverse references)
            (reverse calls)
            diags
            imported-syms
            export-aliases)))
