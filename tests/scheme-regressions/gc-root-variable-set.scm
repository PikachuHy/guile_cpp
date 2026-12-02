;; Latent: variable-set! (modules.cpp) stores without the generational write
;; barrier. Passes today because subr calls tenure the nursery first; meant to
;; fail if that convention changes or under a GC stress/verify mode.
(define v (make-variable #f))
(define (fill n) (if (> n 0) (begin (cons n n) (fill (- n 1)))))
(define (step i)
  (variable-set! v (list i (string-append "p" (number->string i)) (* i 1.5)))
  (fill 2000)
  (let ((x (variable-ref v)))
    (and (= (car x) i)
         (equal? (cadr x) (string-append "p" (number->string i)))
         (= (caddr x) (* i 1.5)))))
(define (loop i bad) (if (= i 20000) bad (loop (+ i 1) (if (step i) bad (+ bad 1)))))
(write (loop 0 0)) (newline)
