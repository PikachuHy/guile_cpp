(define signals 0)
(define (on-signal signo) (set! signals (+ signals 1)))

(dynamic-wind
  (lambda () (sigaction SIGUSR1 on-signal))
  (lambda ()
    ;; Raise the same signal twice while delivery to Scheme is blocked.
    (call-with-blocked-asyncs
     (lambda ()
       (raise SIGUSR1)
       (raise SIGUSR1)))
    (write signals) (newline)
    ;; Once the pending handler has run, another raise delivers again.
    (raise SIGUSR1)
    (write signals) (newline))
  (lambda () (sigaction SIGUSR1 #f)))
