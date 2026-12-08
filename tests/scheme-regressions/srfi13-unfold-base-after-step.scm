(use-modules (srfi srfi-13))

(define (build unfold)
  (let ((base (string-copy "A")))
    (let ((result
           (unfold zero? (lambda (seed) #\x)
                   (lambda (seed)
                     ;; Guile combines the base with this character before stepping.
                     (string-set! base 0 #\B)
                     (- seed 1))
                   1 base)))
      (list result base))))

(write (map build (list string-unfold string-unfold-right)))
(newline)
