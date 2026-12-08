;; ============================================================================
;; guile-lsp/parser.scm — Error-Recovering Guile Scheme Lexer & AST Parser
;;
;; Produces:
;;   parse-result = #(parse-result forms tokens comments diagnostics line-count)
;;   node         = #(node kind val sl sc el ec children)
;;   token        = #(tok kind text sl sc el ec)
;;   comment      = #(comment kind text sl sc el ec)
;;   diagnostic   = #(diag sl sc el ec severity code message)
;;
;; All line and column coordinates are 0-based (matching LSP Range).
;; ============================================================================

(define-module (guile-lsp parser)
  #:use-module (srfi srfi-13)
  #:use-module (guile-lsp compat)
  #:use-module (guile-lsp json)
  #:export (parse-guile-source
            parse-result-forms
            parse-result-tokens
            parse-result-comments
            parse-result-diagnostics
            parse-result-line-count
            parse-result-datum-comments
            node?
            node-kind
            node-val
            node-sl
            node-sc
            node-el
            node-ec
            node-children
            node-symbol?
            node-list?
            node-string?
            node-keyword?
            node-contains-pos?
            tok-kind
            tok-text
            tok-sl
            tok-sc
            tok-el
            tok-ec
            comment-kind
            comment-text
            comment-sl
            comment-sc
            comment-el
            comment-ec
            make-diag
            diag-sl
            diag-sc
            diag-el
            diag-ec
            diag-severity
            diag-code
            diag-message
            delimiter-char?
            identifier-char?))

;; Accessors
(define (parse-result-forms r) (vector-ref r 1))
(define (parse-result-tokens r) (vector-ref r 2))
(define (parse-result-comments r) (vector-ref r 3))
(define (parse-result-diagnostics r) (vector-ref r 4))
(define (parse-result-line-count r) (vector-ref r 5))
(define (parse-result-datum-comments r)
  (if (> (vector-length r) 6) (vector-ref r 6) '()))

(define (make-node kind val sl sc el ec children)
  (vector 'node kind val sl sc el ec children))
(define (node? x) (and (vector? x) (= (vector-length x) 8) (eq? (vector-ref x 0) 'node)))
(define (node-kind n) (vector-ref n 1))
(define (node-val n) (vector-ref n 2))
(define (node-sl n) (vector-ref n 3))
(define (node-sc n) (vector-ref n 4))
(define (node-el n) (vector-ref n 5))
(define (node-ec n) (vector-ref n 6))
(define (node-children n) (vector-ref n 7))

(define (node-symbol? n) (and (node? n) (eq? (node-kind n) 'symbol)))
(define (node-list? n) (and (node? n) (eq? (node-kind n) 'list)))
(define (node-string? n) (and (node? n) (eq? (node-kind n) 'string)))
(define (node-keyword? n) (and (node? n) (eq? (node-kind n) 'keyword)))

(define (pos<=? l1 c1 l2 c2)
  (or (< l1 l2) (and (= l1 l2) (<= c1 c2))))

(define (node-contains-pos? n line col)
  (and (pos<=? (node-sl n) (node-sc n) line col)
       (pos<=? line col (node-el n) (node-ec n))))

(define (make-tok kind text sl sc el ec)
  (vector 'tok kind text sl sc el ec))
(define (tok-kind t) (vector-ref t 1))
(define (tok-text t) (vector-ref t 2))
(define (tok-sl t) (vector-ref t 3))
(define (tok-sc t) (vector-ref t 4))
(define (tok-el t) (vector-ref t 5))
(define (tok-ec t) (vector-ref t 6))

(define (make-comment kind text sl sc el ec)
  (vector 'comment kind text sl sc el ec))
(define (comment-kind c) (vector-ref c 1))
(define (comment-text c) (vector-ref c 2))
(define (comment-sl c) (vector-ref c 3))
(define (comment-sc c) (vector-ref c 4))
(define (comment-el c) (vector-ref c 5))
(define (comment-ec c) (vector-ref c 6))

;; severity: 1=Error, 2=Warning, 3=Information, 4=Hint
(define (make-diag sl sc el ec severity code message)
  (vector 'diag sl sc el ec severity code message))
(define (diag-sl d) (vector-ref d 1))
(define (diag-sc d) (vector-ref d 2))
(define (diag-el d) (vector-ref d 3))
(define (diag-ec d) (vector-ref d 4))
(define (diag-severity d) (vector-ref d 5))
(define (diag-code d) (vector-ref d 6))
(define (diag-message d) (vector-ref d 7))

(define (whitespace-char? c)
  (or (char=? c #\space)
      (char=? c #\tab)
      (char=? c #\newline)
      (char=? c #\return)
      (char=? c #\page)))

(define (delimiter-char? c)
  (or (whitespace-char? c)
      (char=? c #\()
      (char=? c #\))
      (char=? c #\[)
      (char=? c #\])
      (char=? c #\")
      (char=? c #\;)
      (char=? c #\')
      (char=? c #\`)
      (char=? c #\,)))

(define (identifier-char? c)
  (not (or (delimiter-char? c) (char=? c #\#))))

(define (safe-string->number s)
  (catch #t
    (lambda () (string->number s))
    (lambda (key . _args) (eq? key 'out-of-range))))

(define (looks-like-number? s)
  (let ((n (string-length s)))
    (if (= n 0)
        #f
        (let ((c0 (string-ref s 0)))
          (cond
            ((char-numeric? c0)
             (or (safe-string->number s) #f))
            ((and (or (char=? c0 #\+) (char=? c0 #\-) (char=? c0 #\.))
                  (> n 1))
             (or (safe-string->number s)
                 (string-ci=? s "+inf.0")
                 (string-ci=? s "-inf.0")
                 (string-ci=? s "+nan.0")
                 (string-ci=? s "-nan.0")))
            (else #f))))))

;; ============================================================================
;; Tokenizer
;; ============================================================================

(define (lex-guile source)
  (let ((len (string-length source))
        (pos 0)
        (line 0)
        (col 0)
        (tokens '())
        (comments '())
        (diags '()))

    (define (peek)
      (if (< pos len) (string-ref source pos) #f))

    (define (peek-at offset)
      (let ((i (+ pos offset)))
        (if (< i len) (string-ref source i) #f)))

    (define (advance!)
      (let ((c (string-ref source pos)))
        (set! pos (+ pos 1))
        (cond
          ((char=? c #\newline)
           (set! line (+ line 1))
           (set! col 0))
          ((char=? c #\return)
           (when (and (< pos len) (char=? (string-ref source pos) #\newline))
             (set! pos (+ pos 1)))
           (set! line (+ line 1))
           (set! col 0))
          (else
           (if *byte-strings?*
               (let ((b (char->integer c)))
                 (cond
                   ((< b 128) (set! col (+ col 1)))
                   ((and (>= b 128) (<= b 191)) #f)
                   ((and (>= b 192) (<= b 239)) (set! col (+ col 1)))
                   ((and (>= b 240) (<= b 247)) (set! col (+ col 2)))
                   (else (set! col (+ col 1)))))
               (set! col (+ col (if (>= (char->integer c) #x10000) 2 1))))))
        c))

    (define (emit-tok! kind text sl sc el ec)
      (set! tokens (cons (make-tok kind text sl sc el ec) tokens)))

    (define (emit-comment! kind text sl sc el ec)
      (set! comments (cons (make-comment kind text sl sc el ec) comments)))

    (define (emit-diag! sl sc el ec sev code msg)
      (set! diags (cons (make-diag sl sc el ec sev code msg) diags)))

    (define (scan-line-comment!)
      (let ((sl line) (sc col) (start pos))
        (let loop ()
          (let ((c (peek)))
            (when (and c (not (char=? c #\newline)) (not (char=? c #\return)))
              (advance!)
              (loop))))
        (emit-comment! 'line (substring source start pos) sl sc line col)))

    (define (scan-block-comment!)
      ;; Expects current pos at '#|'
      (let ((sl line) (sc col) (start pos))
        (advance!) (advance!)
        (let loop ((depth 1))
          (cond
            ((= depth 0)
             (emit-comment! 'block (substring source start pos) sl sc line col))
            ((>= pos len)
             (emit-diag! sl sc line col 1 "E0002" "Unterminated #| ... |# block comment")
             (emit-comment! 'block (substring source start pos) sl sc line col))
            ((and (char=? (peek) #\#) (eqv? (peek-at 1) #\|))
             (advance!) (advance!)
             (loop (+ depth 1)))
            ((and (char=? (peek) #\|) (eqv? (peek-at 1) #\#))
             (advance!) (advance!)
             (loop (- depth 1)))
            (else
             (advance!)
             (loop depth))))))

    (define (scan-shebang-comment!)
      ;; Expects current pos at '#!'
      (let ((sl line) (sc col) (start pos))
        (advance!) (advance!)
        (let loop ()
          (cond
            ((>= pos len)
             (emit-diag! sl sc line col 1 "E0002" "Unterminated #! ... !# block comment")
             (emit-comment! 'shebang (substring source start pos) sl sc line col))
            ((and (char=? (peek) #\!) (eqv? (peek-at 1) #\#))
             (advance!) (advance!)
             (emit-comment! 'shebang (substring source start pos) sl sc line col))
            (else
             (advance!)
             (loop))))))

    (define (scan-string!)
      (let ((sl line) (sc col) (out (open-output-string)))
        (advance!) ; opening '"'
        (let loop ()
          (cond
            ((>= pos len)
             (emit-diag! sl sc line col 1 "E0001" "Unterminated string literal")
             (emit-tok! 'string (get-output-string out) sl sc line col))
            (else
             (let ((c (advance!)))
               (cond
                 ((char=? c #\")
                  (emit-tok! 'string (get-output-string out) sl sc line col))
                 ((char=? c #\\)
                  (if (< pos len)
                      (let ((e (advance!)))
                        (cond
                          ((char=? e #\n) (write-char #\newline out))
                          ((char=? e #\t) (write-char #\tab out))
                          ((char=? e #\r) (write-char #\return out))
                          ((char=? e #\") (write-char #\" out))
                          ((char=? e #\\) (write-char #\\ out))
                          ((char=? e #\0) (write-char #\nul out))
                          ((char=? e #\return) (write-char #\newline out))
                          (else (write-char e out)))
                        (loop))
                      (begin
                        (emit-diag! sl sc line col 1 "E0001" "Unterminated string escape")
                        (emit-tok! 'string (get-output-string out) sl sc line col))))
                 ((char=? c #\return)
                  (write-char #\newline out)
                  (loop))
                 (else
                  (write-char c out)
                  (loop)))))))))

    (define (scan-extended-symbol-brace!)
      ;; Guile #{...}# extended identifier
      (let ((sl line) (sc col) (out (open-output-string)))
        (advance!) (advance!) ; skip #{
        (let loop ()
          (cond
            ((>= pos len)
             (emit-diag! sl sc line col 1 "E0003" "Unterminated #{...}# extended symbol")
             (emit-tok! 'symbol (get-output-string out) sl sc line col))
            ((and (char=? (peek) #\}) (eqv? (peek-at 1) #\#))
             (advance!) (advance!)
             (emit-tok! 'symbol (get-output-string out) sl sc line col))
            ((char=? (peek) #\\)
             (advance!)
             (when (< pos len) (write-char (advance!) out))
             (loop))
            (else
             (write-char (advance!) out)
             (loop))))))

    (define (has-closing-pipe-on-line?)
      ;; Look ahead from pos+1 for an unescaped '|' before newline/EOF, rejecting
      ;; Guile 1.8 standalone '|' operators like `(define | logior) ; a | b`,
      ;; `(define | "|")`, or `(+ (| 1 2) (| 3 4))` while preserving R7RS `||` and `|foo (bar|`.
      (if (>= (+ pos 1) len)
          #f
          (let ((ws-after? (whitespace-char? (string-ref source (+ pos 1)))))
            (let loop ((i (+ pos 1)) (pdepth 0))
              (if (>= i len)
                  #f
                  (let ((ch (string-ref source i)))
                    (cond
                      ((or (char=? ch #\newline) (char=? ch #\return)) #f)
                      ((char=? ch #\\) (loop (+ i 2) pdepth))
                      ((char=? ch #\|) #t)
                      ((or (char=? ch #\() (char=? ch #\[))
                       (if ws-after? #f (loop (+ i 1) (+ pdepth 1))))
                      ((or (char=? ch #\)) (char=? ch #\]))
                       (if (or ws-after? (= pdepth 0)) #f (loop (+ i 1) (- pdepth 1))))
                      ((and ws-after? (or (char=? ch #\") (char=? ch #\;))) #f)
                      (else (loop (+ i 1) pdepth)))))))))

    (define (scan-pipe-symbol!)
      ;; R7RS / Guile 2+ |...| identifier
      (let ((sl line) (sc col) (out (open-output-string)))
        (advance!) ; skip |
        (let loop ()
          (cond
            ((>= pos len)
             (emit-diag! sl sc line col 1 "E0003" "Unterminated |...| symbol")
             (emit-tok! 'symbol (get-output-string out) sl sc line col))
            ((char=? (peek) #\|)
             (advance!)
             (emit-tok! 'symbol (get-output-string out) sl sc line col))
            ((char=? (peek) #\\)
             (advance!)
             (when (< pos len) (write-char (advance!) out))
             (loop))
            (else
             (write-char (advance!) out)
             (loop))))))

    (define (scan-atom-rest!)
      (let ((start pos))
        (let loop ()
          (let ((c (peek)))
            (when (and c (not (delimiter-char? c)))
              (advance!)
              (loop))))
        (substring source start pos)))

    (define (scan-hash!)
      (let ((sl line) (sc col))
        (let ((c1 (peek-at 1)))
          (cond
            ((not c1)
             (advance!)
             (emit-diag! sl sc line col 1 "E0004" "Unexpected '#' at end of file"))
            ((char=? c1 #\|) (scan-block-comment!))
            ((char=? c1 #\!) (scan-shebang-comment!))
            ((char=? c1 #\{) (scan-extended-symbol-brace!))
            ((char=? c1 #\;)
             (advance!) (advance!)
             (emit-tok! 'datum-comment "#;" sl sc line col))
            ((char=? c1 #\()
             (advance!) (advance!)
             (emit-tok! 'vec-open "#(" sl sc line col))
            ((char=? c1 #\:)
             (advance!) (advance!)
             (let ((name (scan-atom-rest!)))
               (emit-tok! 'keyword (string-append "#:" name) sl sc line col)))
            ((char=? c1 #\\)
             (advance!) (advance!)
             (if (< pos len)
                 (let ((start pos)
                       (first-c (advance!)))
                   ;; Character names like #\newline, #\space, #\x0a, or multi-byte UTF-8 char literals
                   (cond
                     ((and *byte-strings?* (>= (char->integer first-c) 128))
                      (let loop ()
                        (let ((c (peek)))
                          (when (and c
                                     (>= (char->integer c) #x80)
                                     (< (char->integer c) #xC0))
                            (advance!)
                            (loop)))))
                     ((or (char-alphabetic? first-c) (char-numeric? first-c))
                      (let loop ()
                        (let ((c (peek)))
                          (when (and c (not (delimiter-char? c)))
                            (advance!)
                            (loop))))))
                   (emit-tok! 'char (string-append "#\\" (substring source start pos))
                              sl sc line col))
                 (emit-diag! sl sc line col 1 "E0004" "Incomplete character literal #\\")))
            ((char=? c1 #\')
             (advance!) (advance!)
             (emit-tok! 'syntax "#'" sl sc line col))
            ((char=? c1 #\`)
             (advance!) (advance!)
             (emit-tok! 'quasisyntax "#`" sl sc line col))
            ((char=? c1 #\,)
             (advance!) (advance!)
             (if (eqv? (peek) #\@)
                 (begin (advance!) (emit-tok! 'unsyntax-splicing "#,@" sl sc line col))
                 (emit-tok! 'unsyntax "#," sl sc line col)))
            ((char=? c1 #\*)
             ;; Bitvector #*0101
             (advance!) (advance!)
             (let ((bits (scan-atom-rest!)))
               (emit-tok! 'bitvector (string-append "#*" bits) sl sc line col)))
            (else
             ;; #t, #f, #nil, #x..., #b..., #o..., #d..., #e..., #i..., #u8(...), #2u32(...)
             (advance!)
             (let ((rest (scan-atom-rest!)))
               (cond
                 ((or (string-ci=? rest "t") (string-ci=? rest "true"))
                  (emit-tok! 'boolean "#t" sl sc line col))
                 ((or (string-ci=? rest "f") (string-ci=? rest "false"))
                  (emit-tok! 'boolean "#f" sl sc line col))
                 ((string-ci=? rest "nil")
                  (emit-tok! 'boolean "#nil" sl sc line col))
                 ((and (> (string-length rest) 0)
                       (eqv? (peek) #\())
                  ;; Uniform vector / array e.g. #u8( ... ), #vu8( ... ), #f64( ... ), #2(...)
                  (advance!)
                  (emit-tok! 'uvec-open (string-append "#" rest "(") sl sc line col))
                 ((or (string-prefix-ci? "x" rest)
                      (string-prefix-ci? "o" rest)
                      (string-prefix-ci? "b" rest)
                      (string-prefix-ci? "d" rest)
                      (string-prefix-ci? "e" rest)
                      (string-prefix-ci? "i" rest))
                  (emit-tok! 'number (string-append "#" rest) sl sc line col))
                 (else
                  (emit-tok! 'hash-atom (string-append "#" rest) sl sc line col)))))))))

    ;; Main lexer loop
    (let loop ()
      (let ((c (peek)))
        (when c
          (cond
            ((whitespace-char? c)
             (advance!)
             (loop))
            ((char=? c #\;)
             (scan-line-comment!)
             (loop))
            ((char=? c #\")
             (scan-string!)
             (loop))
            ((char=? c #\|)
             (if (has-closing-pipe-on-line?)
                 (scan-pipe-symbol!)
                 (let* ((sl line)
                        (sc col)
                        (text (scan-atom-rest!)))
                   (emit-tok! 'symbol text sl sc line col)))
             (loop))
            ((char=? c #\#)
             (scan-hash!)
             (loop))
            ((char=? c #\()
             (let ((sl line) (sc col))
               (advance!)
               (emit-tok! 'lparen "(" sl sc line col))
             (loop))
            ((char=? c #\))
             (let ((sl line) (sc col))
               (advance!)
               (emit-tok! 'rparen ")" sl sc line col))
             (loop))
            ((char=? c #\[)
             (let ((sl line) (sc col))
               (advance!)
               (emit-tok! 'lbrack "[" sl sc line col))
             (loop))
            ((char=? c #\])
             (let ((sl line) (sc col))
               (advance!)
               (emit-tok! 'rbrack "]" sl sc line col))
             (loop))
            ((char=? c #\')
             (let ((sl line) (sc col))
               (advance!)
               (emit-tok! 'quote "'" sl sc line col))
             (loop))
            ((char=? c #\`)
             (let ((sl line) (sc col))
               (advance!)
               (emit-tok! 'quasiquote "`" sl sc line col))
             (loop))
            ((char=? c #\,)
             (let ((sl line) (sc col))
               (advance!)
               (if (eqv? (peek) #\@)
                   (begin (advance!) (emit-tok! 'unquote-splicing ",@" sl sc line col))
                   (emit-tok! 'unquote "," sl sc line col)))
             (loop))
            (else
             (let* ((sl line)
                    (sc col)
                    (text (scan-atom-rest!)))
               (cond
                 ((string=? text ".")
                  (emit-tok! 'dot "." sl sc line col))
                 ((looks-like-number? text)
                  (emit-tok! 'number text sl sc line col))
                 (else
                  (emit-tok! 'symbol text sl sc line col))))
             (loop))))))

    (vector (reverse tokens) (reverse comments) (reverse diags) (+ line 1))))

;; ============================================================================
;; Recursive-Descent S-Expression Parser with Error Recovery
;; ============================================================================

(define (parse-guile-source source)
  (let* ((lexed (lex-guile source))
         (tok-list (vector-ref lexed 0))
         (comments (vector-ref lexed 1))
         (diags (vector-ref lexed 2))
         (line-count (vector-ref lexed 3))
         (toks (list->vector tok-list))
         (ntoks (vector-length toks))
         (idx 0))

    (define (add-diag! sl sc el ec sev code msg)
      (set! diags (cons (make-diag sl sc el ec sev code msg) diags)))

    (define (cur-tok)
      (if (< idx ntoks) (vector-ref toks idx) #f))

    (define (next-tok!)
      (let ((t (vector-ref toks idx)))
        (set! idx (+ idx 1))
        t))

    (define *max-parse-depth* 256)
    (define depth-exceeded? #f)
    (define datum-comment-ranges '())

    (define (record-datum-comment! tok skipped-node)
      (let ((sl (tok-sl tok))
            (sc (tok-sc tok))
            (el (if skipped-node (node-el skipped-node) (tok-el tok)))
            (ec (if skipped-node (node-ec skipped-node) (tok-ec tok))))
        (set! datum-comment-ranges (cons (vector sl sc el ec) datum-comment-ranges))))

    (define (parse-seq! open-tok close-kind node-kind val depth)
      (let ((sl (tok-sl open-tok))
            (sc (tok-sc open-tok))
            (expected-close (if (eq? close-kind 'rparen) ")" "]")))
        (let loop ((acc '()) (last-el (tok-el open-tok)) (last-ec (tok-ec open-tok)))
          (let ((t (cur-tok)))
            (cond
              ((not t)
               (add-diag! sl sc last-el last-ec 1 "E0005"
                          (string-append "Unclosed '" (tok-text open-tok)
                                         "' — expected '" expected-close "'"))
               (make-node node-kind val sl sc last-el last-ec (reverse acc)))
              ((eq? (tok-kind t) close-kind)
               (next-tok!)
               (make-node node-kind val sl sc (tok-el t) (tok-ec t) (reverse acc)))
              ((or (eq? (tok-kind t) 'rparen) (eq? (tok-kind t) 'rbrack))
               ;; Mismatched closing delimiter
               (add-diag! (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) 1 "E0006"
                          (string-append "Mismatched closing delimiter '" (tok-text t)
                                         "' — expected '" expected-close "'"))
               (next-tok!)
               (make-node node-kind val sl sc (tok-el t) (tok-ec t) (reverse acc)))
              ((eq? (tok-kind t) 'datum-comment)
               (next-tok!)
               ;; Parse and discard commented datum without consuming closing delimiters
               (let ((nt (cur-tok)))
                 (if (or (not nt) (eq? (tok-kind nt) 'rparen) (eq? (tok-kind nt) 'rbrack))
                     (begin
                       (add-diag! (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) 1 "E0007"
                                  "Expected datum after '#;'")
                       (record-datum-comment! t #f))
                     (let ((skipped (parse-form! (+ depth 1))))
                       (unless skipped
                         (add-diag! (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) 1 "E0007"
                                    "Expected datum after '#;'"))
                       (record-datum-comment! t skipped))))
               (loop acc last-el last-ec))
              (else
               (let ((child (parse-form! (+ depth 1))))
                 (if child
                     (loop (cons child acc) (node-el child) (node-ec child))
                     (loop acc last-el last-ec)))))))))

    (define (parse-prefix! tok kind depth)
      (let ((sl (tok-sl tok))
            (sc (tok-sc tok))
            (nt (cur-tok)))
        (let ((inner (if (or (not nt) (eq? (tok-kind nt) 'rparen) (eq? (tok-kind nt) 'rbrack))
                         #f
                         (parse-form! (+ depth 1)))))
          (if inner
              (make-node kind (tok-text tok) sl sc (node-el inner) (node-ec inner) (list inner))
              (begin
                (add-diag! sl sc (tok-el tok) (tok-ec tok) 1 "E0007"
                           (string-append "Expected datum after '" (tok-text tok) "'"))
                (make-node kind (tok-text tok) sl sc (tok-el tok) (tok-ec tok) '()))))))

    (define (parse-form! depth)
      (let ((t (cur-tok)))
        (cond
          ((not t) #f)
          ((> depth *max-parse-depth*)
           (unless depth-exceeded?
             (set! depth-exceeded? #t)
             (add-diag! (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) 1 "E0009"
                        "Maximum nesting depth exceeded"))
           (next-tok!)
           (make-node 'error (tok-text t) (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) '()))
          (else
           (let ((k (tok-kind t)))
             (cond
               ((eq? k 'datum-comment)
                (next-tok!)
                (let ((nt (cur-tok)))
                  (if (or (not nt) (eq? (tok-kind nt) 'rparen) (eq? (tok-kind nt) 'rbrack))
                      (begin
                        (add-diag! (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) 1 "E0007"
                                   "Expected datum after '#;'")
                        (record-datum-comment! t #f)
                        #f)
                      (let ((skipped (parse-form! (+ depth 1))))
                        (unless skipped
                          (add-diag! (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) 1 "E0007"
                                     "Expected datum after '#;'"))
                        (record-datum-comment! t skipped)
                        (let ((nt2 (cur-tok)))
                          (if (or (not nt2)
                                  (eq? (tok-kind nt2) 'rparen)
                                  (eq? (tok-kind nt2) 'rbrack))
                              #f
                              (parse-form! (+ depth 1))))))))
               ((eq? k 'lparen)
                (next-tok!)
                (parse-seq! t 'rparen 'list "(" (+ depth 1)))
               ((eq? k 'lbrack)
                (next-tok!)
                (parse-seq! t 'rbrack 'list "[" (+ depth 1)))
               ((eq? k 'vec-open)
                (next-tok!)
                (parse-seq! t 'rparen 'vector "#(" (+ depth 1)))
               ((eq? k 'uvec-open)
                (next-tok!)
                (parse-seq! t 'rparen 'bytevector (tok-text t) (+ depth 1)))
               ((or (eq? k 'rparen) (eq? k 'rbrack))
                (next-tok!)
                (add-diag! (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) 1 "E0008"
                           (string-append "Unexpected closing delimiter '" (tok-text t) "'"))
                (make-node 'error (tok-text t) (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) '()))
               ((or (eq? k 'quote) (eq? k 'quasiquote)
                    (eq? k 'unquote) (eq? k 'unquote-splicing)
                    (eq? k 'syntax) (eq? k 'quasisyntax)
                    (eq? k 'unsyntax) (eq? k 'unsyntax-splicing))
                (next-tok!)
                (parse-prefix! t k (+ depth 1)))
               ((eq? k 'symbol)
                (next-tok!)
                (make-node 'symbol (tok-text t) (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) '()))
               ((eq? k 'keyword)
                (next-tok!)
                (make-node 'keyword (tok-text t) (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) '()))
               ((eq? k 'number)
                (next-tok!)
                (make-node 'number (tok-text t) (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) '()))
               ((eq? k 'string)
                (next-tok!)
                (make-node 'string (tok-text t) (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) '()))
               ((eq? k 'char)
                (next-tok!)
                (make-node 'char (tok-text t) (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) '()))
               ((eq? k 'boolean)
                (next-tok!)
                (make-node 'boolean (tok-text t) (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) '()))
               ((eq? k 'dot)
                (next-tok!)
                (make-node 'dot "." (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) '()))
               (else
                (next-tok!)
                (make-node 'atom (tok-text t) (tok-sl t) (tok-sc t) (tok-el t) (tok-ec t) '()))))))))

    (let loop ((forms '()))
      (if (>= idx ntoks)
          (vector 'parse-result (reverse forms) tok-list comments (reverse diags)
                  line-count (reverse datum-comment-ranges))
          (let ((f (parse-form! 0)))
            (if f
                (loop (cons f forms))
                (loop forms)))))))
