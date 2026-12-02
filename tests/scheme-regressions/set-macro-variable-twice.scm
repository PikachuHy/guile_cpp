(define x 0)
(defmacro location () 'x)
(define (put n) (set! (location) n))
(define (put-and-read n)
  (catch #t
    (lambda () (put n) x)
    (lambda (key . args) key)))

(write (put-and-read 1)) (newline)
(write (put-and-read 2)) (newline)
(write x) (newline)
