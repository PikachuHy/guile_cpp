(define (observe)
  (let* ((input (list 'one 'two))
         (result `(prefix ,@input)))
    ;; Mutate only the caller's input and observe the previously built result.
    (set-car! input 'edited)
    result))

(write (observe)) (newline)
(write (observe)) (newline)

;; A splice must supply a list even when it is the last element.
(define (splice value)
  (catch #t
    (lambda () (quasiquote (prefix (unquote-splicing value))))
    (lambda (key . args) key)))
(write (map splice (list '(a b) 'end '(a . tail)))) (newline)
