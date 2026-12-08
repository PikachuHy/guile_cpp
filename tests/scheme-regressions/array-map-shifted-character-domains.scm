(define (observe target-bounds)
  (let ((src (make-typed-array 'a #\x '(2 3)))
        (dst (make-typed-array 'a #\o target-bounds))
        (calls 0))
    (let ((status
           (catch #t
             (lambda ()
               (array-map! dst (lambda (ch) (set! calls (+ calls 1)) ch) src)
               'copied)
             (lambda (key . args) key))))
      (list status calls (array->list dst)))))

(write (observe '(2 3))) (newline)
(write (observe '(7 8))) (newline)
