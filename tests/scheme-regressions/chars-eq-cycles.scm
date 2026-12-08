;; Review Round 15: src/chars.cpp validation and src/eq.cpp cyclic/DAG equal?, NaN consistency, and GC roots

(use-modules (oop goops))

(define (err-key thunk)
  (catch #t (lambda () (thunk) 'no-error) (lambda (k . a) k)))

;; 1. Character comparison predicates must validate 1-arg and trailing args even on short-circuit
(write (list 'char-cmp-validation
             (char=?)
             (char<?)
             (char=? #\a)
             (char-ci<? #\a)
             (err-key (lambda () (char=? 42)))
             (err-key (lambda () (char<? "abc")))
             (err-key (lambda () (char<=? 'sym)))
             (err-key (lambda () (char>? #f)))
             (err-key (lambda () (char>=? '())))
             (err-key (lambda () (char-ci=? 1)))
             (err-key (lambda () (char-ci<? #\b #\a 42)))
             (err-key (lambda () (char=? #\a #\b "bad")))
             (err-key (lambda () (char-ci>=? #\a #\z 99)))))
(newline)

;; 2. equal? on 2-branch cyclic vectors, cyclic car+cdr pairs, and deep shared DAGs must terminate fast
(let ((v1 (vector #f #f))
      (v2 (vector #f #f))
      (v3 (vector #f #f))
      (p1 (cons #f #f))
      (p2 (cons #f #f))
      (p3 (cons #f 1)))
  (vector-set! v1 0 v1) (vector-set! v1 1 v1)
  (vector-set! v2 0 v2) (vector-set! v2 1 v2)
  (vector-set! v3 0 v3) (vector-set! v3 1 99)
  (set-car! p1 p1) (set-cdr! p1 p1)
  (set-car! p2 p2) (set-cdr! p2 p2)
  (set-car! p3 p3)
  (letrec ((make-dag (lambda (n leaf)
                       (if (= n 0) leaf
                           (let ((sub (make-dag (- n 1) leaf)))
                             (cons sub sub))))))
    (write (list 'equal-cycles-and-dags
                 (equal? v1 v2)
                 (equal? v1 v3)
                 (equal? p1 p2)
                 (equal? p1 p3)
                 (equal? (make-dag 35 'a) (make-dag 35 'a))
                 (equal? (make-dag 35 'a) (make-dag 35 'b))))))
(newline)

;; 3. Guile 1.8.8 eqv? vs equal? on NaN and signed zero (matching numbers.test)
(let* ((n1 (+ +nan.0 0.0))
       (n2 (- +nan.0))
       (c1 (make-rectangular +nan.0 1.0))
       (c2 (make-rectangular (- +nan.0) 1.0))
       (ht (make-hash-table)))
  (hashv-set! ht n1 'found)
  (write (list 'equal-nan-and-zero
               (eqv? n1 n2)
               (equal? n1 n2)
               (equal? (list n1) (list n2))
               (equal? c1 c2)
               (hashv-ref ht n2)
               (eqv? 0.0 -0.0)
               (equal? 0.0 -0.0))))
(newline)

;; 4. GOOPS equal? triggering (gc) inside nested lists and vectors
(define-class <r15-box> ()
  (val #:init-keyword #:val #:getter r15-val))

(define-method (equal? (a <r15-box>) (b <r15-box>))
  (gc)
  (equal? (r15-val a) (r15-val b)))

(let ((a (list (vector (make <r15-box> #:val 1) (make <r15-box> #:val 2))
               (make <r15-box> #:val '(x y))))
      (b (list (vector (make <r15-box> #:val 1) (make <r15-box> #:val 2))
               (make <r15-box> #:val '(x y))))
      (c (list (vector (make <r15-box> #:val 1) (make <r15-box> #:val 3))
               (make <r15-box> #:val '(x y)))))
  (gc)
  (write (list 'equal-goops-gc (equal? a b) (equal? a c))))
(newline)
