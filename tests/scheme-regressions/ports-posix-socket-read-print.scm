;; Regression: ports peek-char line/column, port->fdes GC survival, environ clear,
;; SA_RESTART, setsockopt/getsockopt, vector/array reader validation,
;; cyclic vector printing, symbol escaping, and 0-rank / lower-bound array printing.
(define (err-key thunk) (catch #t thunk (lambda (k . a) k)))

(define r-peek
  (list (let ((p (open-input-string "abc\ndef")))
          (read-char p) (read-char p) (read-char p)
          (let ((b (port-column p))) (peek-char p) (list b (port-column p))))
        (let ((p (open-input-string "\tx")))
          (peek-char p) (port-column p))))

(define r-fdes-gc
  (let ((fd (let ((p (open-input-file "/dev/null"))) (port->fdes p))))
    (gc) (gc)
    (close-fdes fd)
    #t))

(define r-env
  (begin
    (setenv "GUILE_REG_ENV_TEST" "1")
    (environ '())
    (getenv "GUILE_REG_ENV_TEST")))

(define r-sa (integer? SA_RESTART))

(define r-sock
  (let ((s (socket AF_INET SOCK_STREAM 0)))
    (setsockopt s SOL_SOCKET SO_REUSEADDR 1)
    (let ((v (getsockopt s SOL_SOCKET SO_REUSEADDR)))
      (close-port s)
      (> v 0))))

(define r-read-print
  (list (symbol? (err-key (lambda () (read (open-input-string "#(1 . 2)")))))
        (symbol? (err-key (lambda () (read (open-input-string "#1@+()")))))
        (let ((v (vector #f #f)))
          (vector-set! v 0 v) (vector-set! v 1 v)
          (string? (object->string v)))
        (object->string (list 1 (string->symbol ".") 2))
        (object->string (make-array 'x))
        (object->string (make-array 0 '(2 4)))))

(write (list r-peek r-fdes-gc r-env r-sa r-sock r-read-print))
(newline)
