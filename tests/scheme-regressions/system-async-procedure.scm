(define calls 0)
(define (tick) (set! calls (+ calls 1)))

;; The callback runs when control leaves the blocked dynamic extent.
(write (call-with-blocked-asyncs
         (lambda ()
           (system-async-mark tick)
           calls)))
(newline)
(write calls) (newline)
