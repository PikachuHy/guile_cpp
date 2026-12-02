(define received 0)
(define previous (sigaction SIGUSR1))

(dynamic-wind
  (lambda ()
    (sigaction SIGUSR1 (lambda (signo) (set! received (+ received 1)))))
  (lambda ()
    (let ((inside (call-with-blocked-asyncs
                    (lambda ()
                      (kill (getpid) SIGUSR1)
                      received))))
      (write inside) (newline)
      (write received) (newline)))
  (lambda ()
    (sigaction SIGUSR1 (car previous) (cdr previous))))
