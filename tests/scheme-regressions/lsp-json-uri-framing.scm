;; Round 102: guile-lsp/json.scm safety and RFC 8259 / URI / LSP framing contracts:
;; 1. json-parse must not crash on signed/invalid \u escapes (e.g. "\u-001", "\u+00a")
;;    and must handle trailing commas without emitting phantom ("" . null) entries.
;; 2. json-encode must emit "null" for non-finite / complex numbers (+nan.0, +inf.0, 1+2i).
;; 3. uri->path must not crash on "%-1"/"%+1" and must strip "file://localhost".
;; 4. read-lsp-message must reject non-integer/negative/complex Content-Length and return #f on truncated EOF.

(define *repo-root* (dirname (dirname (dirname (car (command-line))))))
(set! %load-path (cons (string-append *repo-root* "/lsp") %load-path))
(use-modules (guile-lsp json))

(define (safe thunk)
  (catch #t thunk (lambda (k . _) (list 'err k))))

;; 1. json-parse invalid \u escapes and trailing comma
(define r1
  (list (safe (lambda () (json-parse "\"\\u-001\"")))
        (safe (lambda () (json-parse "\"\\u+00a\"")))
        (safe (lambda () (json-parse "\"\\u0041\"")))
        (safe (lambda () (json-parse "{\"a\":1,}")))))

;; 2. json-encode non-finite & complex numbers
(define r2
  (list (json-encode +nan.0)
        (json-encode +inf.0)
        (json-encode -inf.0)
        (json-encode 1+2i)
        (json-encode 42)
        (json-encode 0.5)))

;; 3. uri->path edge cases
(define r3
  (list (safe (lambda () (uri->path "file:///tmp/a%-1b.scm")))
        (safe (lambda () (uri->path "file:///tmp/a%+1b.scm")))
        (uri->path "file://localhost/tmp/hello%20world.scm")
        (uri->path (path->uri "/tmp/a?b#c%20d.scm"))))

;; 4. read-lsp-message invalid Content-Length and truncated EOF
(define r4
  (list (safe (lambda ()
                (call-with-input-string "Content-Length: 1+2i\r\n\r\n{}" read-lsp-message)))
        (safe (lambda ()
                (call-with-input-string "Content-Length: -5\r\n\r\n{}" read-lsp-message)))
        (safe (lambda ()
                (call-with-input-string "Content-Length: 50\r\n\r\n{\"a\":1}" read-lsp-message)))
        (safe (lambda ()
                (call-with-input-string "Content-Length: 7\r\n\r\n{\"a\":1}" read-lsp-message)))))

(write (list r1 r2 r3 r4))
(newline)
