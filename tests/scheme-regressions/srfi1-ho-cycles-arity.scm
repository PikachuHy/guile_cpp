;; Review Round 22: SRFI-1 higher-order circular-list cycle detection & procedure arity validation

(use-modules (srfi srfi-1))

(define (err-key thunk)
  (catch #t (lambda () (thunk) 'ok) (lambda (k . a) k)))

;; 1. Circular lists must throw wrong-type-arg instead of hanging infinitely
(let ((cyc (list 1 2 3))
      (acyc (list (cons 'a 1) (cons 'b 2))))
  (set-cdr! (cddr cyc) cyc)
  (set-cdr! (cdr acyc) acyc)
  (write (list 'srfi1-circular-lists
               ;; Matching member/assoc on circular list still succeeds before cycle completes
               (car (member 2 cyc))
               (cdr (assoc 'b acyc))
               ;; Non-matching / full-traversal ops detect cycle and raise wrong-type-arg
               (err-key (lambda () (member 99 cyc)))
               (err-key (lambda () (assoc 'z acyc)))
               (err-key (lambda () (delete 99 cyc)))
               (err-key (lambda () (delete! 99 cyc)))
               (err-key (lambda () (delete-duplicates cyc)))
               (err-key (lambda () (delete-duplicates! cyc)))
               (err-key (lambda () (remove even? cyc)))
               (err-key (lambda () (remove! even? cyc)))
               (err-key (lambda () (partition even? cyc)))
               (err-key (lambda () (partition! even? cyc)))
               (err-key (lambda () (reduce + 0 cyc)))
               (err-key (lambda () (reduce-right + 0 cyc))))))
(newline)

;; 2. Upfront arity validation even on empty lists (and through procedure-with-setter)
(let ((p1 (lambda (x) x))
      (p0 (lambda () 1))
      (pws1 (make-procedure-with-setter (lambda (x) x) (lambda (x v) v))))
  (write (list 'srfi1-ho-arity
               (err-key (lambda () (fold p1 0 '() '())))
               (err-key (lambda () (fold pws1 0 '())))
               (err-key (lambda () (reduce p1 0 '())))
               (err-key (lambda () (reduce-right p1 0 '())))
               (err-key (lambda () (delete 1 '() p1)))
               (err-key (lambda () (delete! 1 '() p1)))
               (err-key (lambda () (delete-duplicates '() p1)))
               (err-key (lambda () (delete-duplicates! '() p1)))
               (err-key (lambda () (member 1 '() p1)))
               (err-key (lambda () (assoc 'a '() p1)))
               (err-key (lambda () (list-tabulate 0 p0)))
               (err-key (lambda () (remove p0 '())))
               (err-key (lambda () (partition p0 '()))))))
(newline)
