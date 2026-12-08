;; A memoizing transformer can inspect its call site before expanding it.
(define expansions 0)
(define describe-site
  (procedure->memoizing-macro
    (lambda (form env)
      (set! expansions (+ expansions 1))
      (list 'quote (if (symbol? (car form)) (car form) 'other)))))

(define (run operator)
  (operator unused))

(let* ((first (run describe-site))
       (second (run describe-site)))
  (write (list first second expansions))
  (newline))
