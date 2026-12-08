(use-modules (srfi srfi-1))

(define (observe input)
  (let ((seen '()))
    (let ((result (catch #t
                    (lambda ()
                      (map-in-order
                       (lambda (element)
                         (set! seen (cons element seen))
                         element)
                       input))
                    (lambda (key . args) key))))
      (list result (reverse seen)))))

(write (observe '(a b))) (newline)
(write (observe '(a b . tail))) (newline)
