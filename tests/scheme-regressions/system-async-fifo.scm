(define events '())
(define (record value) (set! events (cons value events)))
(call-with-blocked-asyncs
 (lambda ()
   (system-async-mark (lambda () (record 'first)))
   (system-async-mark (lambda () (record 'second)))
   (system-async-mark (lambda () (record 'third)))))
(write (reverse events)) (newline)
