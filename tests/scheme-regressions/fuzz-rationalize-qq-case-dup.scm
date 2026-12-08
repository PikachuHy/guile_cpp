;; Regression test for bugs found during 1000-iteration differential fuzzing:
;; 1. rationalize on finite integer-valued reals (0.0, -0.0, 1.0, 2.0, ±1e20) returns exact integer.
;; 2. Nested quasiquote unquote containing unquote-splicing (``(x ,,@b), ``#(,,@b), 3-level ```).
;; 3. case rejects eqv?-duplicate labels with syntax-error (while allowing non-eqv? 1 vs 1.0).

(define (try-key thunk)
  (catch #t
    (lambda () (list 'ok (thunk)))
    (lambda (k . _) (list 'err k))))

;; 1. rationalize exactness on integer-valued reals
(define r-rat
  (map (lambda (p)
         (let ((v (rationalize (car p) (cdr p))))
           (list v (exact? v))))
       (list (cons 0.0 1/10)
             (cons -0.0 0.25)
             (cons 0.0 +inf.0)
             (cons 1.0 0)
             (cons 1.0 0.25)
             (cons 2.0 0.5)
             (cons -3.0 +inf.0)
             (cons 1e20 1)
             (cons -1e20 0.5)
             (cons 0.5 1/10)
             (cons 3/10 1/10))))

;; 2. Nested quasiquote unquote + unquote-splicing (2-level & 3-level, list & vector)
(define r-qq
  (let ((a 1) (b '(2 3)))
    (list ``(x ,a ,,a ,@b ,,@b)
          ``#(,a ,,a ,@b ,,@b)
          ```(x ,a ,,a ,,,a ,,@b ,,,@b))))

;; 3. case duplicate label syntax validation
(define r-case
  (list (try-key (lambda () (eval '(case 1 ((1 1) 'a)) (interaction-environment))))
        (try-key (lambda () (eval '(case 'b ((a b) 1) ((b c) 2) (else 3)) (interaction-environment))))
        (try-key (lambda () (eval '(case #\a ((#\a) 1) ((#\a) 2)) (interaction-environment))))
        (try-key (lambda () (eval '(case 100000000000000000000
                                     ((100000000000000000000) 1)
                                     ((100000000000000000000) 2))
                                  (interaction-environment))))
        (try-key (lambda () (eval '(case 1 ((1) 'exact) ((1.0) 'inexact)) (interaction-environment))))
        (try-key (lambda () (eval '(case 1.0 ((1) 'exact) ((1.0) 'inexact)) (interaction-environment))))))

(write (list r-rat r-qq r-case))
(newline)
