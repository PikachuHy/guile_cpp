(define core (resolve-module '(guile)))
(define original-get (module-ref core 'get-output-string))
(define (render val)
  (call-with-output-string (lambda (port) (display val port))))

(dynamic-wind
  (lambda () (module-set! core 'get-output-string (lambda (p) "replacement")))
  (lambda ()
    (write (render "a")) (newline)
    (write (render "b")) (newline))
  (lambda () (module-set! core 'get-output-string original-get)))
(write (render "c")) (newline)

(define original-open (module-ref core 'open-input-string))
(define (read-first) (call-with-input-string "A" read-char))
(dynamic-wind
  (lambda ()
    (module-set! core 'open-input-string (lambda (s) (original-open "B"))))
  (lambda ()
    (write (read-first)) (newline)
    (write (read-first)) (newline))
  (lambda () (module-set! core 'open-input-string original-open)))
(write (read-first)) (newline)
