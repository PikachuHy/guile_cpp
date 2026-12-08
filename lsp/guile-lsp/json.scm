;; ============================================================================
;; guile-lsp/json.scm — Pure-Guile JSON Parser, Encoder & LSP Stdio Framing
;; Compatible with Guile 1.8 (guile_cpp) and GNU Guile 2.x / 3.x.
;;
;; Value representation:
;;   object  -> (obj . ((key . val) ...))
;;   array   -> (arr . (v1 v2 ...))
;;   string  -> Scheme string
;;   number  -> Scheme number
;;   boolean -> #t / #f
;;   null    -> 'null
;; ============================================================================

(define-module (guile-lsp json)
  #:use-module (srfi srfi-13)
  #:use-module (ice-9 rdelim)
  #:use-module (guile-lsp compat)
  #:export (*byte-strings?*
            json-obj?
            json-arr?
            json-obj
            json-arr
            json-ref
            json-ref-path
            json-ref-string
            json-ref-int
            json-ref-path-string
            json-ref-path-int
            json-escape-to-port
            json-encode
            json-parse
            utf8-byte-length
            ensure-utf8-stdio!
            read-lsp-message
            read-lsp-message-ex
            write-lsp-message
            send-response
            send-error
            send-notification
            uri->path
            path->uri
            utf16-col->string-index
            string-index->utf16-col))

;; Detect whether Scheme strings are raw UTF-8 byte sequences (Guile 1.8)
;; or Unicode codepoint strings (Guile 2/3).
(define *byte-strings?*
  (catch #t
    (lambda () (integer->char 256) #f)
    (lambda _ #t)))

(define (json-obj? x) (and (pair? x) (eq? (car x) 'obj)))
(define (json-arr? x) (and (pair? x) (eq? (car x) 'arr)))
(define (json-obj . pairs) (cons 'obj pairs))
(define (json-arr . items) (cons 'arr items))

(define (json-ref obj key default)
  (if (json-obj? obj)
      (let ((p (assoc key (cdr obj))))
        (if p (cdr p) default))
      default))

(define (json-ref-path obj keys default)
  (if (null? keys)
      obj
      (let ((next (json-ref obj (car keys) 'missing)))
        (if (eq? next 'missing)
            default
            (json-ref-path next (cdr keys) default)))))

(define (json-ref-string obj key default)
  (let ((v (json-ref obj key default)))
    (if (string? v) v default)))

(define (json-ref-int obj key default)
  (let ((v (json-ref obj key default)))
    (if (and (integer? v) (exact? v)) v default)))

(define (json-ref-path-string obj keys default)
  (let ((v (json-ref-path obj keys default)))
    (if (string? v) v default)))

(define (json-ref-path-int obj keys default)
  (let ((v (json-ref-path obj keys default)))
    (if (and (integer? v) (exact? v)) v default)))

(define (codepoint->utf8-bytes cp)
  (cond
    ((< cp #x80)
     (list cp))
    ((< cp #x800)
     (list (logior #xC0 (ash cp -6))
           (logior #x80 (logand cp #x3F))))
    ((< cp #x10000)
     (list (logior #xE0 (ash cp -12))
           (logior #x80 (logand (ash cp -6) #x3F))
           (logior #x80 (logand cp #x3F))))
    (else
     (list (logior #xF0 (ash cp -18))
           (logior #x80 (logand (ash cp -12) #x3F))
           (logior #x80 (logand (ash cp -6) #x3F))
           (logior #x80 (logand cp #x3F))))))

(define (emit-codepoint-utf8! cp out)
  (if (not *byte-strings?*)
      (write-char (integer->char cp) out)
      (for-each (lambda (b) (write-char (integer->char b) out))
                (codepoint->utf8-bytes cp))))

(define *hex-digits* "0123456789abcdef")

(define (hex-digit-val c)
  (let ((n (char->integer c)))
    (cond
      ((and (>= n 48) (<= n 57)) (- n 48))
      ((and (>= n 65) (<= n 70)) (+ 10 (- n 65)))
      ((and (>= n 97) (<= n 102)) (+ 10 (- n 97)))
      (else #f))))

(define (parse-hex-uint s start len)
  (if (> (+ start len) (string-length s))
      #f
      (let loop ((i 0) (acc 0))
        (if (= i len)
            acc
            (let ((d (hex-digit-val (string-ref s (+ start i)))))
              (if d
                  (loop (+ i 1) (+ (* acc 16) d))
                  #f))))))

(define (parse-dec-uint s)
  (let ((n (string-length s)))
    (if (= n 0)
        #f
        (let loop ((i 0) (acc 0))
          (if (= i n)
              acc
              (let ((c (char->integer (string-ref s i))))
                (if (and (>= c 48) (<= c 57))
                    (loop (+ i 1) (+ (* acc 10) (- c 48)))
                    #f)))))))

(define (json-escape-to-port s out)
  (let ((n (string-length s)))
    (let loop ((i 0))
      (when (< i n)
        (let* ((c (string-ref s i))
               (code (char->integer c)))
          (cond
            ((char=? c #\") (display "\\\"" out))
            ((char=? c #\\) (display "\\\\" out))
            ((char=? c #\newline) (display "\\n" out))
            ((char=? c #\return) (display "\\r" out))
            ((char=? c #\tab) (display "\\t" out))
            ((char=? c #\backspace) (display "\\b" out))
            ((char=? c #\page) (display "\\f" out))
            ((< code 32)
             (display "\\u00" out)
             (write-char (string-ref *hex-digits* (quotient code 16)) out)
             (write-char (string-ref *hex-digits* (remainder code 16)) out))
            (else (write-char c out))))
        (loop (+ i 1))))))

(define (json-encode-to-port v out)
  (cond
    ((eq? v 'null) (display "null" out))
    ((eq? v #t) (display "true" out))
    ((eq? v #f) (display "false" out))
    ((number? v)
     (if (and (real? v) (= (- v v) 0))
         (if (and (exact? v) (integer? v))
             (display (number->string v) out)
             (let ((f (exact->inexact v)))
               (if (= (- f f) 0)
                   (display (number->string f) out)
                   (display "null" out))))
         (display "null" out)))
    ((string? v)
     (write-char #\" out)
     (json-escape-to-port v out)
     (write-char #\" out))
    ((json-arr? v)
     (write-char #\[ out)
     (let loop ((xs (cdr v)) (first? #t))
       (when (pair? xs)
         (if (not first?) (write-char #\, out))
         (json-encode-to-port (car xs) out)
         (loop (cdr xs) #f)))
     (write-char #\] out))
    ((json-obj? v)
     (write-char #\{ out)
     (let loop ((xs (cdr v)) (first? #t))
       (when (pair? xs)
         (if (not first?) (write-char #\, out))
         (let ((kv (car xs)))
           (write-char #\" out)
           (json-escape-to-port (car kv) out)
           (display "\":" out)
           (json-encode-to-port (cdr kv) out))
         (loop (cdr xs) #f)))
     (write-char #\} out))
    (else (display "null" out))))

(define (json-encode v)
  (let ((out (open-output-string)))
    (json-encode-to-port v out)
    (get-output-string out)))

(define (json-parse s)
  (let ((n (string-length s))
        (pos 0))
    (define (skip-ws!)
      (let loop ()
        (when (< pos n)
          (let ((c (string-ref s pos)))
            (when (or (char=? c #\space) (char=? c #\tab)
                      (char=? c #\newline) (char=? c #\return))
              (set! pos (+ pos 1))
              (loop))))))
    (define (parse-str!)
      (set! pos (+ pos 1))
      (let ((out (open-output-string)))
        (let loop ()
          (if (>= pos n)
              (throw 'json-parse-error "Unterminated JSON string")
              (let ((c (string-ref s pos)))
                (set! pos (+ pos 1))
                (cond
                  ((char=? c #\") (get-output-string out))
                  ((< (char->integer c) 32)
                   (throw 'json-parse-error "Unescaped control character in JSON string"))
                  ((char=? c #\\)
                   (if (< pos n)
                       (let ((e (string-ref s pos)))
                         (set! pos (+ pos 1))
                         (cond
                           ((char=? e #\") (write-char #\" out))
                           ((char=? e #\\) (write-char #\\ out))
                           ((char=? e #\/) (write-char #\/ out))
                           ((char=? e #\n) (write-char #\newline out))
                           ((char=? e #\r) (write-char #\return out))
                           ((char=? e #\t) (write-char #\tab out))
                           ((char=? e #\b) (write-char #\backspace out))
                           ((char=? e #\f) (write-char #\page out))
                           ((char=? e #\u)
                            (let ((cp (and (<= (+ pos 4) n) (parse-hex-uint s pos 4))))
                              (if cp
                                  (begin
                                    (set! pos (+ pos 4))
                                    (if (and (>= cp #xD800) (<= cp #xDBFF)
                                             (<= (+ pos 6) n)
                                             (char=? (string-ref s pos) #\\)
                                             (char=? (string-ref s (+ pos 1)) #\u))
                                        (let ((lo (parse-hex-uint s (+ pos 2) 4)))
                                          (if (and lo (>= lo #xDC00) (<= lo #xDFFF))
                                              (begin
                                                (set! pos (+ pos 6))
                                                (emit-codepoint-utf8!
                                                 (+ #x10000 (ash (- cp #xD800) 10) (- lo #xDC00))
                                                 out))
                                              (emit-codepoint-utf8! #xFFFD out)))
                                        (emit-codepoint-utf8!
                                         (if (and (>= cp #xD800) (<= cp #xDFFF)) #xFFFD cp)
                                         out)))
                                  (throw 'json-parse-error "Invalid \\u escape in JSON string"))))
                           (else
                            (throw 'json-parse-error "Invalid escape sequence in JSON string"))))
                       (throw 'json-parse-error "Unterminated escape in JSON string"))
                   (loop))
                  (else
                   (write-char c out)
                   (loop))))))))
    (define (parse-num!)
      ;; Strict RFC 8259 number: -?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?
      (let ((start pos))
        (when (and (< pos n) (char=? (string-ref s pos) #\-))
          (set! pos (+ pos 1)))
        (when (>= pos n)
          (throw 'json-parse-error "Invalid JSON number"))
        (let ((d0 (string-ref s pos)))
          (cond
            ((char=? d0 #\0)
             (set! pos (+ pos 1)))
            ((and (char>=? d0 #\1) (char<=? d0 #\9))
             (set! pos (+ pos 1))
             (let loop ()
               (when (and (< pos n) (char-numeric? (string-ref s pos)))
                 (set! pos (+ pos 1))
                 (loop))))
            (else
             (throw 'json-parse-error "Invalid JSON number"))))
        (when (and (< pos n) (char=? (string-ref s pos) #\.))
          (set! pos (+ pos 1))
          (unless (and (< pos n) (char-numeric? (string-ref s pos)))
            (throw 'json-parse-error "Invalid fractional JSON number"))
          (let loop ()
            (when (and (< pos n) (char-numeric? (string-ref s pos)))
              (set! pos (+ pos 1))
              (loop))))
        (when (and (< pos n)
                   (or (char=? (string-ref s pos) #\e)
                       (char=? (string-ref s pos) #\E)))
          (set! pos (+ pos 1))
          (when (and (< pos n)
                     (or (char=? (string-ref s pos) #\+)
                         (char=? (string-ref s pos) #\-)))
            (set! pos (+ pos 1)))
          (unless (and (< pos n) (char-numeric? (string-ref s pos)))
            (throw 'json-parse-error "Invalid exponent in JSON number"))
          (let loop ()
            (when (and (< pos n) (char-numeric? (string-ref s pos)))
              (set! pos (+ pos 1))
              (loop))))
        (let* ((tok (substring s start pos))
               (num (catch #t
                      (lambda () (string->number tok))
                      (lambda _ #f))))
          (if (and num (real? num)
                   (or (exact? num)
                       (and (= num num)
                            (not (and (> num 0) (= num (* num 2.0))))
                            (not (and (< num 0) (= num (* num 2.0)))))))
              num
              (throw 'json-parse-error "JSON number out of range")))))
    (define (parse-val! depth)
      (when (> depth 256)
        (throw 'json-depth-exceeded "JSON nesting depth exceeded"))
      (skip-ws!)
      (if (>= pos n)
          (throw 'json-parse-error "Unexpected end of JSON input")
          (let ((c (string-ref s pos)))
            (cond
              ((char=? c #\") (parse-str!))
              ((char=? c #\{)
               (set! pos (+ pos 1))
               (skip-ws!)
               (if (and (< pos n) (char=? (string-ref s pos) #\}))
                   (begin (set! pos (+ pos 1)) (cons 'obj '()))
                   (let loop ((acc '()))
                     (skip-ws!)
                     (cond
                       ((>= pos n) (throw 'json-parse-error "Unterminated JSON object"))
                       ((not (char=? (string-ref s pos) #\"))
                        (throw 'json-parse-error "Expected string key in JSON object"))
                       (else
                        (let ((k (parse-str!)))
                          (skip-ws!)
                          (if (and (< pos n) (char=? (string-ref s pos) #\:))
                              (set! pos (+ pos 1))
                              (throw 'json-parse-error "Expected ':' in JSON object"))
                          (let ((v (parse-val! (+ depth 1))))
                            (skip-ws!)
                            (cond
                              ((>= pos n) (throw 'json-parse-error "Unterminated JSON object"))
                              ((char=? (string-ref s pos) #\,)
                               (set! pos (+ pos 1))
                               (loop (cons (cons k v) acc)))
                              ((char=? (string-ref s pos) #\})
                               (set! pos (+ pos 1))
                               (cons 'obj (reverse (cons (cons k v) acc))))
                              (else
                               (throw 'json-parse-error "Expected ',' or '}' in JSON object"))))))))))
              ((char=? c #\[)
               (set! pos (+ pos 1))
               (skip-ws!)
               (if (and (< pos n) (char=? (string-ref s pos) #\]))
                   (begin (set! pos (+ pos 1)) (cons 'arr '()))
                   (let loop ((acc '()))
                     (skip-ws!)
                     (cond
                       ((>= pos n) (throw 'json-parse-error "Unterminated JSON array"))
                       (else
                        (let ((v (parse-val! (+ depth 1))))
                          (skip-ws!)
                          (cond
                            ((>= pos n) (throw 'json-parse-error "Unterminated JSON array"))
                            ((char=? (string-ref s pos) #\,)
                             (set! pos (+ pos 1))
                             (loop (cons v acc)))
                            ((char=? (string-ref s pos) #\])
                             (set! pos (+ pos 1))
                             (cons 'arr (reverse (cons v acc))))
                            (else
                             (throw 'json-parse-error "Expected ',' or ']' in JSON array")))))))))
              ((and (<= (+ pos 4) n) (string=? (substring s pos (+ pos 4)) "true"))
               (set! pos (+ pos 4)) #t)
              ((and (<= (+ pos 5) n) (string=? (substring s pos (+ pos 5)) "false"))
               (set! pos (+ pos 5)) #f)
              ((and (<= (+ pos 4) n) (string=? (substring s pos (+ pos 4)) "null"))
               (set! pos (+ pos 4)) 'null)
              (else (parse-num!))))))
    (let ((val (parse-val! 0)))
      (skip-ws!)
      (when (< pos n)
        (throw 'json-parse-error "Trailing characters after JSON value"))
      val)))

;; ============================================================================
;; UTF-8 Byte Length & JSON-RPC 2.0 Content-Length Framing
;; ============================================================================

(define (utf8-byte-length s)
  (if *byte-strings?*
      (string-length s)
      (let ((n (string-length s)))
        (let loop ((i 0) (acc 0))
          (if (= i n)
              acc
              (let ((cp (char->integer (string-ref s i))))
                (loop (+ i 1)
                      (+ acc (cond ((< cp #x80) 1)
                                   ((< cp #x800) 2)
                                   ((< cp #x10000) 3)
                                   (else 4))))))))))

;; Ensure stdio and default file ports use consistent encoding on Guile 2.x/3.x regardless of locale.
;; Stdin uses ISO-8859-1 (1 char = 1 raw byte) so Content-Length byte framing is never corrupted by
;; invalid UTF-8 replacement chars (U+FFFD) or decoding-error partial reads; body bytes are strictly
;; decoded as UTF-8 after consuming the exact Content-Length byte count.
(define (ensure-utf8-stdio!)
  (when (not *byte-strings?*)
    (catch #t
      (lambda ()
        (when (defined? '%default-port-encoding)
          (fluid-set! %default-port-encoding "UTF-8"))
        (when (defined? 'set-port-encoding!)
          (set-port-encoding! (current-input-port) "ISO-8859-1")
          (set-port-encoding! (current-output-port) "UTF-8")))
      (lambda _ #f))))

(define (decode-utf8-bytes-strict bytes)
  ;; Strictly decode raw UTF-8 byte list into a Guile 2/3 Unicode string.
  ;; Rejects truncated, invalid, overlong, and surrogate sequences with 'json-parse-error.
  (let ((out (open-output-string)))
    (let loop ((bs bytes))
      (if (null? bs)
          (get-output-string out)
          (let ((b0 (car bs)))
            (cond
              ((< b0 #x80)
               (write-char (integer->char b0) out)
               (loop (cdr bs)))
              ((and (>= b0 #xC2) (<= b0 #xDF)
                    (pair? (cdr bs))
                    (= (logand (cadr bs) #xC0) #x80))
               (let ((cp (logior (ash (logand b0 #x1F) 6)
                                 (logand (cadr bs) #x3F))))
                 (write-char (integer->char cp) out)
                 (loop (cddr bs))))
              ((and (>= b0 #xE0) (<= b0 #xEF)
                    (pair? (cdr bs)) (pair? (cddr bs))
                    (= (logand (cadr bs) #xC0) #x80)
                    (= (logand (caddr bs) #xC0) #x80))
               (let ((cp (logior (ash (logand b0 #x0F) 12)
                                 (ash (logand (cadr bs) #x3F) 6)
                                 (logand (caddr bs) #x3F))))
                 (if (or (< cp #x800) (and (>= cp #xD800) (<= cp #xDFFF)))
                     (throw 'json-parse-error "Invalid or overlong UTF-8 sequence in LSP body")
                     (begin
                       (write-char (integer->char cp) out)
                       (loop (cdddr bs))))))
              ((and (>= b0 #xF0) (<= b0 #xF4)
                    (pair? (cdr bs)) (pair? (cddr bs)) (pair? (cdddr bs))
                    (= (logand (cadr bs) #xC0) #x80)
                    (= (logand (caddr bs) #xC0) #x80)
                    (= (logand (cadddr bs) #xC0) #x80))
               (let ((cp (logior (ash (logand b0 #x07) 18)
                                 (ash (logand (cadr bs) #x3F) 12)
                                 (ash (logand (caddr bs) #x3F) 6)
                                 (logand (cadddr bs) #x3F))))
                 (if (or (< cp #x10000) (> cp #x10FFFF))
                     (throw 'json-parse-error "Invalid or overlong UTF-8 sequence in LSP body")
                     (begin
                       (write-char (integer->char cp) out)
                       (loop (cddddr bs))))))
              (else
               (throw 'json-parse-error "Invalid UTF-8 byte sequence in LSP body"))))))))

(define (validate-utf8-byte-string! s)
  ;; Strictly validate raw UTF-8 bytes in a Guile 1.8 byte string.
  ;; Rejects truncated, invalid, overlong, and surrogate sequences with 'json-parse-error.
  (let ((n (string-length s)))
    (let loop ((i 0))
      (if (>= i n)
          s
          (let ((b0 (char->integer (string-ref s i))))
            (cond
              ((< b0 #x80)
               (loop (+ i 1)))
              ((and (>= b0 #xC2) (<= b0 #xDF)
                    (< (+ i 1) n)
                    (= (logand (char->integer (string-ref s (+ i 1))) #xC0) #x80))
               (loop (+ i 2)))
              ((and (>= b0 #xE0) (<= b0 #xEF)
                    (< (+ i 2) n))
               (let ((b1 (char->integer (string-ref s (+ i 1))))
                     (b2 (char->integer (string-ref s (+ i 2)))))
                 (if (and (= (logand b1 #xC0) #x80)
                          (= (logand b2 #xC0) #x80))
                     (let ((cp (logior (ash (logand b0 #x0F) 12)
                                       (ash (logand b1 #x3F) 6)
                                       (logand b2 #x3F))))
                       (if (or (< cp #x800) (and (>= cp #xD800) (<= cp #xDFFF)))
                           (throw 'json-parse-error "Invalid or overlong UTF-8 sequence in LSP body")
                           (loop (+ i 3))))
                     (throw 'json-parse-error "Invalid UTF-8 byte sequence in LSP body"))))
              ((and (>= b0 #xF0) (<= b0 #xF4)
                    (< (+ i 3) n))
               (let ((b1 (char->integer (string-ref s (+ i 1))))
                     (b2 (char->integer (string-ref s (+ i 2))))
                     (b3 (char->integer (string-ref s (+ i 3)))))
                 (if (and (= (logand b1 #xC0) #x80)
                          (= (logand b2 #xC0) #x80)
                          (= (logand b3 #xC0) #x80))
                     (let ((cp (logior (ash (logand b0 #x07) 18)
                                       (ash (logand b1 #x3F) 12)
                                       (ash (logand b2 #x3F) 6)
                                       (logand b3 #x3F))))
                       (if (or (< cp #x10000) (> cp #x10FFFF))
                           (throw 'json-parse-error "Invalid or overlong UTF-8 sequence in LSP body")
                           (loop (+ i 4))))
                     (throw 'json-parse-error "Invalid UTF-8 byte sequence in LSP body"))))
              (else
               (throw 'json-parse-error "Invalid UTF-8 byte sequence in LSP body"))))))))

(define (read-exact-bytes port count)
  (cond
    (*byte-strings?*
     (let ((out (open-output-string)))
       (let loop ((rem count))
         (if (= rem 0)
             (validate-utf8-byte-string! (get-output-string out))
             (let ((ch (read-char port)))
               (if (eof-object? ch)
                   #f
                   (begin
                     (write-char ch out)
                     (loop (- rem 1)))))))))
    ((and (defined? 'port-encoding) (equal? (port-encoding port) "ISO-8859-1"))
     ;; Raw-byte port on Guile 2/3: always consume exact `count` bytes first so framing never desyncs,
     ;; then strictly decode UTF-8.
     (let loop ((rem count) (acc '()))
       (if (= rem 0)
           (decode-utf8-bytes-strict (reverse acc))
           (let ((ch (read-char port)))
             (if (eof-object? ch)
                 #f
                 (loop (- rem 1) (cons (char->integer ch) acc)))))))
    (else
     ;; Fallback for UTF-8 string ports (e.g. unit tests via call-with-input-string on Guile 2/3)
     (let ((out (open-output-string)))
       (let loop ((rem count))
         (cond
           ((= rem 0) (get-output-string out))
           ((< rem 0) 'invalid-frame)
           (else
            (let ((ch (catch #t
                        (lambda () (read-char port))
                        (lambda _ 'frame-desync))))
              (cond
                ((eq? ch 'frame-desync) 'invalid-frame)
                ((eof-object? ch) #f)
                (else
                 (write-char ch out)
                 (loop (- rem (let ((cp (char->integer ch)))
                                (cond ((< cp #x80) 1)
                                      ((< cp #x800) 2)
                                      ((< cp #x10000) 3)
                                      (else 4)))))))))))))))

(define *max-lsp-content-length* (* 32 1024 1024))
(define *max-lsp-header-line* 8192)
(define *max-lsp-headers* 64)

(define (read-bounded-header-line port)
  (let ((out (open-output-string)))
    (let loop ((n 0))
      (let ((ch (read-char port)))
        (cond
          ((eof-object? ch)
           (if (= n 0) ch (get-output-string out)))
          ((char=? ch #\newline)
           (get-output-string out))
          ((>= n *max-lsp-header-line*)
           ;; Drain remaining bytes of oversized line until newline or EOF (bounded cap)
           (let drain ((k 0))
             (let ((c2 (read-char port)))
               (cond
                 ((eof-object? c2) c2)
                 ((char=? c2 #\newline) 'header-too-long)
                 ((>= k (* 64 *max-lsp-header-line*)) 'eof)
                 (else (drain (+ k 1)))))))
          (else
           (write-char ch out)
           (loop (+ n 1))))))))

(define (read-lsp-message-ex port)
  (let loop ((content-len #f) (bad-len? #f) (hdr-count 0))
    (let ((line (read-bounded-header-line port)))
      (cond
        ((or (eof-object? line) (eq? line 'eof)) 'eof)
        ((eq? line 'header-too-long) 'frame-desync)
        ((> hdr-count *max-lsp-headers*) 'frame-desync)
        (else
         (let ((trimmed (string-trim-right
                         line
                         (lambda (c) (or (char=? c #\return) (char=? c #\newline))))))
           (if (= (string-length trimmed) 0)
               (cond
                 (bad-len?
                  'invalid-frame)
                 ((and content-len (>= content-len 0))
                  (let ((body (read-exact-bytes port content-len)))
                    (cond
                      ((eq? body 'invalid-frame) 'frame-desync)
                      (body (json-parse body))
                      (else 'eof))))
                 (else
                  (loop #f #f (+ hdr-count 1))))
               (let ((ci (string-index trimmed #\:)))
                 (if (and ci
                          (string-ci=? (string-trim-both (substring trimmed 0 ci))
                                       "Content-Length"))
                     (let ((len (parse-dec-uint
                                 (string-trim-both (substring trimmed (+ ci 1))))))
                       (if (or (not len)
                               (> len *max-lsp-content-length*)
                               (and content-len (not (= content-len len))))
                           (loop content-len #t (+ hdr-count 1))
                           (loop len bad-len? (+ hdr-count 1))))
                     (loop content-len bad-len? (+ hdr-count 1)))))))))))

(define (read-lsp-message port)
  (let ((r (read-lsp-message-ex port)))
    (if (or (eq? r 'eof) (eq? r 'invalid-frame) (eq? r 'frame-desync)) #f r)))

(define (write-lsp-message obj)
  (let* ((body (json-encode obj))
         (blen (utf8-byte-length body))
         (out (current-output-port)))
    (display "Content-Length: " out)
    (display (number->string blen) out)
    (display "\r\n\r\n" out)
    (display body out)
    (force-output out)))

(define (send-response id result)
  (write-lsp-message
   `(obj ("jsonrpc" . "2.0")
         ("id" . ,id)
         ("result" . ,result))))

(define (send-error id code message)
  (write-lsp-message
   `(obj ("jsonrpc" . "2.0")
         ("id" . ,id)
         ("error" . (obj ("code" . ,code)
                         ("message" . ,message))))))

(define (send-notification method params)
  (write-lsp-message
   `(obj ("jsonrpc" . "2.0")
         ("method" . ,method)
         ("params" . ,params))))

;; ============================================================================
;; File URI Utilities
;; ============================================================================

(define (decode-utf8-bytes-to-port! bytes out)
  ;; Decode a list of integer bytes (0..255) into Unicode chars on Guile 2/3,
  ;; or write raw byte chars on Guile 1.8.
  (if *byte-strings?*
      (for-each (lambda (b) (write-char (integer->char b) out)) bytes)
      (let loop ((bs bytes))
        (when (pair? bs)
          (let ((b0 (car bs)))
            (cond
              ((< b0 #x80)
               (write-char (integer->char b0) out)
               (loop (cdr bs)))
              ((and (>= b0 #xC2) (<= b0 #xDF)
                    (pair? (cdr bs))
                    (= (logand (cadr bs) #xC0) #x80))
               (let ((cp (logior (ash (logand b0 #x1F) 6)
                                 (logand (cadr bs) #x3F))))
                 (write-char (integer->char cp) out)
                 (loop (cddr bs))))
              ((and (>= b0 #xE0) (<= b0 #xEF)
                    (pair? (cdr bs)) (pair? (cddr bs))
                    (= (logand (cadr bs) #xC0) #x80)
                    (= (logand (caddr bs) #xC0) #x80))
                 (let ((cp (logior (ash (logand b0 #x0F) 12)
                                   (ash (logand (cadr bs) #x3F) 6)
                                   (logand (caddr bs) #x3F))))
                   (write-char (integer->char (if (or (< cp #x800) (and (>= cp #xD800) (<= cp #xDFFF))) #xFFFD cp)) out)
                   (loop (cdddr bs))))
                ((and (>= b0 #xF0) (<= b0 #xF4)
                      (pair? (cdr bs)) (pair? (cddr bs)) (pair? (cdddr bs))
                      (= (logand (cadr bs) #xC0) #x80)
                      (= (logand (caddr bs) #xC0) #x80)
                      (= (logand (cadddr bs) #xC0) #x80))
                 (let ((cp (logior (ash (logand b0 #x07) 18)
                                   (ash (logand (cadr bs) #x3F) 12)
                                   (ash (logand (caddr bs) #x3F) 6)
                                   (logand (cadddr bs) #x3F))))
                   (write-char (integer->char (if (or (< cp #x10000) (> cp #x10FFFF)) #xFFFD cp)) out)
                   (loop (cddddr bs))))
              (else
               (write-char (integer->char #xFFFD) out)
               (loop (cdr bs)))))))))

(define (uri->path uri)
  (if (not (string? uri))
      #f
      (let ((raw (cond
                   ((string-prefix? "file://localhost/" uri) (substring uri 16))
                   ((string-prefix? "file://" uri) (substring uri 7))
                   (else uri))))
        (let ((n (string-length raw))
              (out (open-output-string)))
          (let loop ((i 0) (pct-bytes '()))
            (define (flush-pct!)
              (when (pair? pct-bytes)
                (decode-utf8-bytes-to-port! (reverse pct-bytes) out)))
            (if (>= i n)
                (begin
                  (flush-pct!)
                  (let ((res (get-output-string out)))
                    (if (string-index res #\nul) #f res)))
                (let ((ch (string-ref raw i)))
                  (cond
                    ((char=? ch #\nul) #f)
                    ((and (char=? ch #\%) (<= (+ i 3) n))
                     (let ((cp (parse-hex-uint raw (+ i 1) 2)))
                       (cond
                         ((and cp (= cp 0)) #f)
                         (cp (loop (+ i 3) (cons cp pct-bytes)))
                         (else (flush-pct!) (write-char #\% out) (loop (+ i 1) '())))))
                    (else (flush-pct!) (write-char ch out) (loop (+ i 1) '()))))))))))

(define (path->uri path)
  (if (string-prefix? "file://" path)
      path
      (let ((n (string-length path))
            (hex "0123456789ABCDEF")
            (out (open-output-string)))
        (display "file://" out)
        (let loop ((i 0))
          (when (< i n)
            (let* ((c (string-ref path i))
                   (b (char->integer c)))
              (cond
                ((or (<= b 32) (>= b 127)
                     (char=? c #\#) (char=? c #\%) (char=? c #\?)
                     (char=? c #\[) (char=? c #\]))
                 (let ((bytes (if (and (not *byte-strings?*) (>= b 128))
                                  (codepoint->utf8-bytes b)
                                  (list b))))
                   (for-each
                    (lambda (ub)
                      (write-char #\% out)
                      (write-char (string-ref hex (quotient ub 16)) out)
                      (write-char (string-ref hex (remainder ub 16)) out))
                    bytes)))
                (else (write-char c out))))
            (loop (+ i 1))))
        (get-output-string out))))

;; Convert a 0-based LSP UTF-16 code-unit column into a Scheme string index on a single line.
(define (utf16-col->string-index line-str utf16-col)
  (let ((n (string-length line-str)))
    (if (<= utf16-col 0)
        0
        (if *byte-strings?*
            (let loop ((i 0) (u 0))
              (cond
                ((or (>= i n) (>= u utf16-col)) i)
                (else
                 (let ((b (char->integer (string-ref line-str i))))
                   (cond
                     ((< b 128) (loop (+ i 1) (+ u 1)))
                     ((and (>= b 192) (<= b 223)) (loop (min n (+ i 2)) (+ u 1)))
                     ((and (>= b 224) (<= b 239)) (loop (min n (+ i 3)) (+ u 1)))
                     ((and (>= b 240) (<= b 247)) (loop (min n (+ i 4)) (+ u 2)))
                     (else (loop (+ i 1) (+ u 1))))))))
            (let loop ((i 0) (u 0))
              (cond
                ((or (>= i n) (>= u utf16-col)) i)
                (else
                 (let ((cp (char->integer (string-ref line-str i))))
                   (loop (+ i 1) (+ u (if (>= cp #x10000) 2 1)))))))))))

;; Convert a Scheme string index on a single line into a 0-based LSP UTF-16 code-unit column.
(define (string-index->utf16-col line-str idx)
  (let ((lim (max 0 (min idx (string-length line-str)))))
    (if *byte-strings?*
        (let loop ((i 0) (u 0))
          (if (>= i lim)
              u
              (let ((b (char->integer (string-ref line-str i))))
                (cond
                  ((< b 128) (loop (+ i 1) (+ u 1)))
                  ((and (>= b 128) (<= b 191)) (loop (+ i 1) u))
                  ((and (>= b 192) (<= b 239)) (loop (+ i 1) (+ u 1)))
                  ((and (>= b 240) (<= b 247)) (loop (+ i 1) (+ u 2)))
                  (else (loop (+ i 1) (+ u 1)))))))
        (let loop ((i 0) (u 0))
          (if (>= i lim)
              u
              (let ((cp (char->integer (string-ref line-str i))))
                (loop (+ i 1) (+ u (if (>= cp #x10000) 2 1)))))))))
