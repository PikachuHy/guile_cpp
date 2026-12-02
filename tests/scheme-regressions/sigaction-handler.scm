;; Query the installed handler in this subprocess without delivering a signal.
(define (handler signo) #t)
(dynamic-wind
  (lambda () (sigaction SIGUSR1 handler))
  (lambda ()
    (write (eq? handler (car (sigaction SIGUSR1))))
    (newline))
  (lambda () (sigaction SIGUSR1 #f)))
