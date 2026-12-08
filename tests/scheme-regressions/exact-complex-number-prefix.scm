(define (parse s)
  (catch #t
    (lambda ()
      (let ((value (string->number s)))
        (cond ((not value) 'rejected)
              ((exact? value) 'exact)
              (else 'inexact))))
    (lambda (key . args) key)))
;; The zero-imaginary control has a representable exact value.
(write (map parse '("#e3+0i" "#e+i" "#e0+1i" "#e1@1")))
(newline)
