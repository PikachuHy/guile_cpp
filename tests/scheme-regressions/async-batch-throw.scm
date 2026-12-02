(define events '())
(define (record name) (set! events (cons name events)))
(catch 'leave
  (lambda ()
    (call-with-blocked-asyncs
     (lambda ()
       (system-async-mark (lambda () (record 'first) (throw 'leave)))
       (system-async-mark (lambda () (record 'second))))))
  (lambda (key) (record 'caught)))
;; Later registrations still run after the exception.
(system-async-mark (lambda () (record 'fresh)))
(write (reverse events)) (newline)
