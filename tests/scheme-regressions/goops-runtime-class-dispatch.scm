(use-modules (oop goops))

(define delayed (delay 'value))
(define state (current-dynamic-state))
(define <delayed> (class-of delayed))
(define <state> (class-of state))
(define-generic classify)
(define-method (classify (x <delayed>)) 'delayed)
(define-method (classify (x <state>)) 'state)

(write (list (class-name <delayed>) (class-name <state>))) (newline)
(write (list (classify delayed) (classify state))) (newline)
