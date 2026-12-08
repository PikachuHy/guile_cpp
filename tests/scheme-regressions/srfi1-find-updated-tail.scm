(use-modules (srfi srfi-1))

(define (search finder)
  (let ((input (list 'first 'old)))
    (finder (lambda (value)
              (if (eq? value 'first)
                  (set-cdr! input (list 'new)))
              (eq? value 'new))
            input)))

(write (list (search find) (search find-tail)))
(newline)
