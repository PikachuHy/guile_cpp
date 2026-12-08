;; Both one-dimensional arrays have two elements and distinct lower bounds.
(define source (make-array 'a '(2 3)))
(array-set! source 'b 3)
(define target (make-array 'x '(7 8)))
(write (catch #t
         (lambda ()
           (array-copy! source target)
           (array->list target))
         (lambda (key . args) key)))
(newline)
