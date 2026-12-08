(define (observe)
  (let ((hook (make-hook)) (resume #f) (again? #t) (events '()))
    (define (record value) (set! events (cons value events)))
    (add-hook! hook
      (lambda () (record (call/cc (lambda (k) (set! resume k) 'first)))) #t)
    (add-hook! hook (lambda () (record 'next)) #t)
    (run-hook hook)
    (if again?
        (begin (set! again? #f) (resume 'second))
        (reverse events))))

(define (report result)
  (write (if (unspecified? result) 'unspecified result))
  (newline))
(report (observe))
(report (observe))
