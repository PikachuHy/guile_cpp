;; ============================================================================
;; guile-lsp/format.scm — Idiomatic Guile Scheme Indentation Formatter
;;
;; Preserves comments, blank lines, strings, CRLF/LF endings, and line structure
;; while computing canonical Scheme/Guile indentation (body +2 for special forms,
;; aligned first-argument indentation for normal calls, clean top-level reset).
;; ============================================================================

(define-module (guile-lsp format)
  #:use-module (srfi srfi-13)
  #:use-module (guile-lsp json)
  #:export (format-guile-source
            format-guile-range
            format-guile-range-slice
            detect-eol))

;; Forms whose body indents by +2 from opening paren
(define *body-indent-forms*
  (let ((ht (make-hash-table 128)))
    (for-each
     (lambda (s) (hash-set! ht s #t))
     '("define" "define*" "define-public" "define*-public" "define-once"
       "define-macro" "defmacro" "defmacro*" "defmacro-public"
       "define-syntax" "define-syntax-rule"
       "define-module" "define-record-type" "define-immutable-record-type"
       "define-condition-type" "define-class" "define-method"
       "define-generic" "define-accessor" "define-values"
       "lambda" "lambda*" "case-lambda" "case-lambda*"
       "let" "let*" "letrec" "letrec*" "let-values" "let*-values"
       "let-syntax" "letrec-syntax" "let-optional" "let-optional*"
       "let-keywords" "let-keywords*" "and-let*" "receive"
       "fluid-let" "with-fluids" "with-fluids*"
       "when" "unless" "while" "do" "begin" "cond" "case" "match"
       "match-let" "match-let*" "match-lambda" "match-lambda*"
       "catch" "lazy-catch" "with-throw-handler" "dynamic-wind"
       "call-with-input-file" "call-with-output-file"
       "call-with-values" "call/cc" "call-with-current-continuation"
       "with-input-from-file" "with-output-to-file"
       "with-output-to-string" "with-input-from-string"
       "for-each" "map" "filter" "fold" "fold-right" "hash-for-each" "hash-fold"
       "eval-when" "syntax-rules" "syntax-case" "cond-expand" "parameterize"))
    ht))

(define (detect-eol text)
  (let ((n (string-length text)))
    (let loop ((i 0))
      (cond
        ((>= i n) "\n")
        ((char=? (string-ref text i) #\return)
         (if (and (< (+ i 1) n) (char=? (string-ref text (+ i 1)) #\newline))
             "\r\n"
             "\n"))
        ((char=? (string-ref text i) #\newline) "\n")
        (else (loop (+ i 1)))))))

(define (split-lines text)
  (let ((n (string-length text)))
    (let loop ((i 0) (start 0) (acc '()))
      (cond
        ((>= i n)
         (reverse (cons (substring text start n) acc)))
        ((char=? (string-ref text i) #\newline)
         (loop (+ i 1) (+ i 1) (cons (substring text start i) acc)))
        ((char=? (string-ref text i) #\return)
         (let ((next (if (and (< (+ i 1) n) (char=? (string-ref text (+ i 1)) #\newline))
                         (+ i 2)
                         (+ i 1))))
           (loop next next (cons (substring text start i) acc))))
        (else
         (loop (+ i 1) start acc))))))

(define (make-spaces n)
  (if (<= n 0) "" (make-string n #\space)))

(define (strip-leading-ws s)
  (string-trim s (lambda (c) (or (char=? c #\space) (char=? c #\tab)))))

(define (strip-trailing-ws s)
  (string-trim-right s (lambda (c) (or (char=? c #\space) (char=? c #\tab)))))

;; Convert string index on a single line into display character column (UTF-8 aware on Guile 1.8)
(define (char-col-at line idx)
  (let ((lim (max 0 (min idx (string-length line)))))
    (if (not *byte-strings?*)
        lim
        (let loop ((i 0) (c 0))
          (if (>= i lim)
              c
              (let ((b (char->integer (string-ref line i))))
                ;; Skip UTF-8 continuation bytes 0x80..0xBF
                (if (and (>= b #x80) (<= b #xBF))
                    (loop (+ i 1) c)
                    (loop (+ i 1) (+ c 1)))))))))

(define (fmt-delim? c)
  (or (char=? c #\space) (char=? c #\tab)
      (char=? c #\() (char=? c #\))
      (char=? c #\[) (char=? c #\])
      (char=? c #\") (char=? c #\;)
      (char=? c #\') (char=? c #\`)
      (char=? c #\,)))

;; Stack entry: #(open-col head-str first-arg-col open-line)
(define (make-frame open-col head first-arg-col open-line)
  (vector open-col head first-arg-col open-line))
(define (frame-open-col f) (vector-ref f 0))
(define (frame-head f) (vector-ref f 1))
(define (frame-first-arg-col f) (vector-ref f 2))

(define (compute-indent stack trimmed-line)
  (cond
    ((null? stack) 0)
    ;; Top-level-style triple-semicolon comments stay at column 0
    ((string-prefix? ";;;" trimmed-line) 0)
    (else
     (let* ((top (car stack))
            (ocol (frame-open-col top))
            (head (frame-head top))
            (acol (frame-first-arg-col top)))
       (cond
         ((and head (hash-ref *body-indent-forms* head #f))
          (+ ocol 2))
         ((and head (string=? head "if"))
          (if acol acol (+ ocol 4)))
         ((and head (or (string=? head "and") (string=? head "or")))
          (if acol acol (+ ocol (string-length head) 2)))
         (acol acol)
         (else (+ ocol 1)))))))

;; Scan a formatted line and update (list new-stack in-string? block-depth in-shebang?)
(define (scan-line-state line line-idx stack in-string? block-depth in-shebang?)
  (let ((n (string-length line)))
    (define (read-head-at pos)
      ;; pos is right after '(' or '['
      (if (and (< pos n) (not (fmt-delim? (string-ref line pos))))
          (let loop ((j pos))
            (if (and (< j n) (not (fmt-delim? (string-ref line j))))
                (loop (+ j 1))
                (let ((h (substring line pos j)))
                  ;; Find first-arg-col (in character columns) on same line if any
                  (let skip ((k j))
                    (cond
                      ((>= k n) (cons h #f))
                      ((or (char=? (string-ref line k) #\space)
                           (char=? (string-ref line k) #\tab))
                       (skip (+ k 1)))
                      ((or (char=? (string-ref line k) #\;)
                           (char=? (string-ref line k) #\))
                           (char=? (string-ref line k) #\]))
                       (cons h #f))
                      (else (cons h (char-col-at line k))))))))
          (cons #f #f)))

    (define (find-closing-pipe start)
      (if (>= start n)
          #f
          (let ((ws-after? (char-whitespace? (string-ref line start))))
            (let loop ((j start) (pdepth 0))
              (if (>= j n)
                  #f
                  (let ((ch (string-ref line j)))
                    (cond
                      ((char=? ch #\\) (loop (+ j 2) pdepth))
                      ((char=? ch #\|) j)
                      ((or (char=? ch #\() (char=? ch #\[))
                       (if ws-after? #f (loop (+ j 1) (+ pdepth 1))))
                      ((or (char=? ch #\)) (char=? ch #\]))
                       (if (or ws-after? (= pdepth 0)) #f (loop (+ j 1) (- pdepth 1))))
                      ((and ws-after? (or (char=? ch #\") (char=? ch #\;))) #f)
                      (else (loop (+ j 1) pdepth)))))))))

    (let loop ((i 0) (st stack) (in-str in-string?) (bdepth block-depth) (in-sh in-shebang?))
      (if (>= i n)
          (list st in-str bdepth in-sh)
          (let ((c (string-ref line i)))
            (cond
              (in-sh
               (if (and (char=? c #\!) (< (+ i 1) n) (char=? (string-ref line (+ i 1)) #\#))
                   (loop (+ i 2) st #f bdepth #f)
                   (loop (+ i 1) st #f bdepth #t)))
              (in-str
               (cond
                 ((char=? c #\\) (loop (+ i 2) st #t bdepth #f))
                 ((char=? c #\") (loop (+ i 1) st #f bdepth #f))
                 (else (loop (+ i 1) st #t bdepth #f))))
              ((> bdepth 0)
               (cond
                 ((and (char=? c #\#) (< (+ i 1) n) (char=? (string-ref line (+ i 1)) #\|))
                  (loop (+ i 2) st #f (+ bdepth 1) #f))
                 ((and (char=? c #\|) (< (+ i 1) n) (char=? (string-ref line (+ i 1)) #\#))
                  (loop (+ i 2) st #f (- bdepth 1) #f))
                 (else (loop (+ i 1) st #f bdepth #f))))
              ((char=? c #\;)
               ;; Rest of line is comment
               (list st #f bdepth #f))
              ((char=? c #\")
               (loop (+ i 1) st #t bdepth #f))
              ((and (char=? c #\|)
                    (or (= i 0) (fmt-delim? (string-ref line (- i 1)))))
               ;; Only skip |...| pipe symbol when at token start AND closed on this line
               (let ((end-pipe (find-closing-pipe (+ i 1))))
                 (if end-pipe
                     (loop (+ end-pipe 1) st #f bdepth #f)
                     (loop (+ i 1) st #f bdepth #f))))
              ((and (char=? c #\#) (< (+ i 1) n))
               (let ((c1 (string-ref line (+ i 1))))
                 (cond
                   ((char=? c1 #\|) (loop (+ i 2) st #f (+ bdepth 1) #f))
                   ((char=? c1 #\!) (loop (+ i 2) st #f bdepth #t))
                   ((char=? c1 #\;) (loop (+ i 2) st #f bdepth #f))
                   ((char=? c1 #\{)
                    ;; Skip Guile #{...}# extended symbol
                    (let skip-brace ((j (+ i 2)))
                      (cond
                        ((>= j n) (list st #f bdepth #f))
                        ((char=? (string-ref line j) #\\) (skip-brace (+ j 2)))
                        ((and (char=? (string-ref line j) #\})
                              (< (+ j 1) n)
                              (char=? (string-ref line (+ j 1)) #\#))
                         (loop (+ j 2) st #f bdepth #f))
                        (else (skip-brace (+ j 1))))))
                   ((char=? c1 #\\)
                    ;; Character literal #\x or #\space
                    (if (< (+ i 2) n)
                        (let ((first-c (string-ref line (+ i 2))))
                          (if (or (char-alphabetic? first-c) (char-numeric? first-c))
                              (let skip ((j (+ i 3)))
                                (if (and (< j n) (not (fmt-delim? (string-ref line j))))
                                    (skip (+ j 1))
                                    (loop j st #f bdepth #f)))
                              (loop (+ i 3) st #f bdepth #f)))
                        (loop (+ i 2) st #f bdepth #f)))
                   ((char=? c1 #\()
                    (let ((oc (char-col-at line (+ i 1))))
                      (loop (+ i 2) (cons (make-frame oc #f (+ oc 1) line-idx) st) #f bdepth #f)))
                   (else (loop (+ i 1) st #f bdepth #f)))))
              ((or (char=? c #\() (char=? c #\[))
               (let* ((info (read-head-at (+ i 1)))
                      (head (car info))
                      (acol (cdr info))
                      (oc (char-col-at line i)))
                 (loop (+ i 1) (cons (make-frame oc head acol line-idx) st) #f bdepth #f)))
              ((or (char=? c #\)) (char=? c #\]))
               (loop (+ i 1) (if (pair? st) (cdr st) '()) #f bdepth #f))
              (else
               (loop (+ i 1) st #f bdepth #f))))))))

(define (format-lines-internal source start-line end-line)
  (let* ((eol (detect-eol source))
         (lines (split-lines source))
         (out-lines '())
         (slice-lines '()))
    (let loop ((ls lines) (idx 0) (st '()) (in-str #f) (bdepth 0) (in-sh #f))
      (if (null? ls)
          (vector (reverse out-lines) (reverse slice-lines) eol)
          (let* ((raw (car ls))
                 (in-range? (and (>= idx start-line) (<= idx end-line)))
                 (formatted
                  (cond
                    ((not in-range?) raw)
                    ((or in-str (> bdepth 0) in-sh) raw)
                    (else
                     (let ((trimmed (strip-trailing-ws (strip-leading-ws raw))))
                       (if (= (string-length trimmed) 0)
                           ""
                           (let ((ind (compute-indent st trimmed)))
                             (string-append (make-spaces ind) trimmed)))))))
                 (next-state (scan-line-state formatted idx st in-str bdepth in-sh)))
            (set! out-lines (cons formatted out-lines))
            (if in-range?
                (set! slice-lines (cons formatted slice-lines)))
            (loop (cdr ls)
                  (+ idx 1)
                  (list-ref next-state 0)
                  (list-ref next-state 1)
                  (list-ref next-state 2)
                  (list-ref next-state 3)))))))

(define (format-guile-range source start-line end-line)
  (let ((res (format-lines-internal source start-line end-line)))
    (string-join (vector-ref res 0) (vector-ref res 2))))

;; Returns (cons formatted-slice-text original-lines-list) for scoped LSP rangeFormatting edits.
(define (format-guile-range-slice source start-line end-line)
  (let ((res (format-lines-internal source start-line end-line)))
    (cons (string-join (vector-ref res 1) (vector-ref res 2))
          (split-lines source))))

(define (format-guile-source source)
  (format-guile-range source 0 100000000))
