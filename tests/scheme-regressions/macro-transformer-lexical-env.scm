(define choice 'global)
(define current-choice
  (procedure->memoizing-macro
   (lambda (form env) (list 'quote (local-eval 'choice env)))))

(define (choose choice take-branch?)
  (if take-branch? (current-choice) 'skipped))

;; At the expansion site the formal parameter shadows the global choice.
(write (choose 'local #f)) (newline)
(write (choose 'local #f)) (newline)
(write (choose 'local #t)) (newline)
