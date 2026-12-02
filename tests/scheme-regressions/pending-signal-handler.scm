(define events '())
(define (old-handler sig) (set! events (cons 'old events)))
(define (new-handler sig) (set! events (cons 'new events)))

(dynamic-wind
  (lambda () (sigaction SIGUSR1 old-handler))
  (lambda ()
    (call-with-blocked-asyncs
     (lambda ()
       (raise SIGUSR1)
       (sigaction SIGUSR1 new-handler)))
    (raise SIGUSR1)
    (write (reverse events)) (newline))
  (lambda () (sigaction SIGUSR1 #f)))
