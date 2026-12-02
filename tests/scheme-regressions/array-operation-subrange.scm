(define (observe thunk)
  (write (catch #t thunk (lambda (key . args) key))) (newline))

;; Copy into a larger destination, leaving its remaining elements untouched.
(observe (lambda ()
           (let ((target (vector 'x 'x 'x 'x)))
             (array-copy! #(a b) target)
             target)))
;; The first array determines how many elements map and for-each visit.
(observe (lambda ()
           (let ((target (vector #f #f)))
             (array-map! target (lambda (x) x) #(a b c d))
             target)))
(observe (lambda ()
           (let ((seen '()))
             (array-for-each (lambda (x y) (set! seen (cons (list x y) seen)))
                             #(1 2) #(a b c d))
             (reverse seen))))
