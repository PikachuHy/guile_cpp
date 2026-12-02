(defmacro adjust (x) 100)
(defmacro define-local (name)
  (list 'define (list name 'x) '(+ x 1)))

(define (make-worker)
  (lambda (x)
    (define-local adjust)
    (adjust x)))

;; The factory may be compiled between these two calls. Both returned
;; procedures should call their own local adjust.
(define first (make-worker))
(define second (make-worker))
(write (first 4)) (newline)
(write (second 4)) (newline)
