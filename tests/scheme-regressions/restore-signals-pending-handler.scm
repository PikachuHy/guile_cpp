(define initial-handler (car (sigaction SIGUSR1)))
(define count 0)
(define (handler signo) (set! count (+ count 1)))

(sigaction SIGUSR1 handler)
(call-with-blocked-asyncs
 (lambda ()
   (raise SIGUSR1)
   ;; The notification arrived while handler was still installed.
   (restore-signals)))
(write (equal? (car (sigaction SIGUSR1)) initial-handler)) (newline)
(write count) (newline)
