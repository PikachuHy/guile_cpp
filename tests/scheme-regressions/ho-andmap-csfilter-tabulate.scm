;; Review Round 25: and-map/or-map validation & cycle detection, char-set-filter/unfold arity error key, string-tabulate upper bound

(use-modules (srfi srfi-13) (srfi srfi-14))

(define (err-key-subr thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr . r) (list k subr))))

;; 1. and-map and or-map validate procedure, report own subr on improper list, and detect circular lists
(let ((cyc (list 1 2)))
  (set-cdr! (cdr cyc) cyc)
  (write (list 'and-or-map
               (err-key-subr (lambda () (and-map 123 '())))
               (err-key-subr (lambda () (or-map 123 '())))
               (err-key-subr (lambda () (and-map number? (cons 1 2))))
               (err-key-subr (lambda () (or-map string? (cons 1 2))))
               (err-key-subr (lambda () (and-map number? cyc)))
               (err-key-subr (lambda () (or-map string? cyc)))
               ;; Short-circuiting still returns before improper/cyclic tail
               (and-map number? (cons 'a 2))
               (or-map number? cyc)
               (and-map (lambda (x) (+ x 1)) '(1 2 3))
               (or-map (lambda (x) (and (> x 2) x)) '(1 2 3 4)))))
(newline)

;; 2. char-set-filter and char-set-unfold reject excess args with wrong-number-of-args
(write (list 'cs-arity
             (car (err-key-subr (lambda () (char-set-filter char-alphabetic? char-set:ascii char-set:empty 'extra))))
             (car (err-key-subr (lambda () (char-set-unfold null? car cdr '() char-set:empty 'extra))))))
(newline)

;; 3. string-tabulate rejects huge length cleanly with out-of-range
(write (list 'string-tabulate-cap
             (string-tabulate (lambda (i) (integer->char (+ 65 i))) 4)
             (car (err-key-subr (lambda () (string-tabulate integer->char (ash 1 35)))))))
(newline)
