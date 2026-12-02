(define (handler sig) #t)

(dynamic-wind
  (lambda () #t)
  (lambda ()
    (write (catch 'wrong-number-of-args
             (lambda ()
               (sigaction SIGUSR1 handler 0 (current-thread))
               (eq? handler (car (sigaction SIGUSR1))))
             (lambda (key . args) key)))
    (newline))
  (lambda () (sigaction SIGUSR1 #f)))
