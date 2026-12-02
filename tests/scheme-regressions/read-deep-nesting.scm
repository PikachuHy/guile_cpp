;; The reader must not overflow the C stack on deeply nested input; either
;; result or a catchable error is fine. GNU 1.8.8 also crashes (SIGSEGV);
;; the expected file is the target.
(define n 1000000)
(define s (string-append (make-string n #\() (make-string n #\))))
(define r (catch #t (lambda () (read (open-input-string s)) 'read-ok) (lambda (k . a) 'read-error)))
(write (if (memq r '(read-ok read-error)) 'survived r)) (newline)
