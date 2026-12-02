(define (report proc)
  (write (catch #t proc (lambda (key . args) key)))
  (newline))
(report (lambda () (expt  1 18446744073709551616)))
(report (lambda () (expt -1 18446744073709551617)))
(report (lambda () (expt  0 18446744073709551616)))

