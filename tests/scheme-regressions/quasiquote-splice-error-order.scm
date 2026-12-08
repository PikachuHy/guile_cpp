(define (observe value)
  (let ((events '()))
    (define (mark label x) (set! events (cons label events)) x)
    (let ((result
           (catch #t
             (lambda () (quasiquote ((unquote-splicing (mark 'splice value))
                                    (unquote (mark 'tail 'end)))))
             (lambda (key . args) key))))
      (list result (reverse events)))))

(write (observe '(x))) (newline)
(write (observe 'not-a-list)) (newline)
