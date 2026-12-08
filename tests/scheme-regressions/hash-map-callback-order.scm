(define table (make-hash-table 7))
(for-each (lambda (key) (hash-set! table key #t)) '(a b c))

;; Count visits without depending on which keys are visited first.
(define (collect)
  (let ((i 0))
    (hash-map->list (lambda (key value) (set! i (+ i 1)) i) table)))
(write (collect)) (newline)
(write (collect)) (newline)
(write (collect)) (newline)
