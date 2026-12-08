(define (run)
  (let ((saved #f) (history '()))
    (let ((r (call-with-values
              (lambda ()
                (call/cc (lambda (k) (set! saved k) (values 'a 'b))))
              list)))
      (set! history (cons r history))
      (if (null? (cdr history))
          (saved 'again 'more)
          (reverse history)))))
;; Resume the producer and verify the caller records the consumer's new result.
(write (run)) (newline)
(write (run)) (newline)
