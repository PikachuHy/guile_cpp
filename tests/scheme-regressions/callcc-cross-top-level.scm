(define saved #f)
(define events '())
(define (record value) (set! events (cons value events)))

(let ((value (call/cc (lambda (k) (set! saved k) 'first))))
  (record value))
(record 'between)
;; Resuming the earlier expression abandons the rest of this begin.
(begin (saved 'second) (record 'unreachable))
(write (reverse events)) (newline)
