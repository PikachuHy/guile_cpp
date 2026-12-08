(use-modules (oop goops))
(define lookup (module-eval-closure (current-module)))
(define <lookup> (class-of lookup))
(define-generic identify)
(define-method (identify (x <procedure>)) 'procedure)
(define-method (identify (x <lookup>)) 'lookup)

(write (class-name <lookup>)) (newline)
(write (list (identify (lambda () #f)) (identify lookup))) (newline)
