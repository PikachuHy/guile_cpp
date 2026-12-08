;; Round 5 regression test:
;; 1. procedure-environment on non-compact child closures (rest-arg / 7+ args) with CellCar/CellCdr upvalues
;; 2. procedure-environment & local-eval set! on CompactClosure with >8 (12) upvalues
;; 3. Desugared for-each/map cold fallback captures enclosing locals for procedure-environment
;; 4. case with GOOPS eqv? works identically for <=8 and >8 datums (symbols and fixnums) in --no-jit and JIT

(use-modules (oop goops))

;; 1. Non-compact child closures (rest-arg and 7-arg) capturing outer CellCar (a) and CellCdr (b)
(define base-f (let ((dummy 0)) (lambda () dummy)))
(define cell-env
  (cons (cons (cons 'a 'b) (cons 10 20))
        (procedure-environment base-f)))
(define outer-rest
  (local-eval '(lambda () (lambda (. rest) (cons a b))) cell-env))
(define inner-rest (outer-rest))
(define outer-7
  (local-eval '(lambda () (lambda (p1 p2 p3 p4 p5 p6 p7) (cons a b))) cell-env))
(define inner-7 (outer-7))

(define r-rest-call (inner-rest))
(define r-rest-env
  (catch #t
    (lambda () (local-eval '(cons a b) (procedure-environment inner-rest)))
    (lambda (k . args) k)))
(define r-7-env
  (catch #t
    (lambda () (local-eval '(cons a b) (procedure-environment inner-7)))
    (lambda (k . args) k)))
(catch #t
  (lambda () (local-eval '(set! a 111) (procedure-environment inner-rest)))
  (lambda (k . args) #f))
(define r-rest-after-set (inner-rest))
(define r-7-after-set (inner-7 1 2 3 4 5 6 7))

;; 2. CompactClosure with 12 upvalues + procedure-environment + local-eval set!
(define (make-12-uv)
  (let ((v1 1) (v2 2) (v3 3) (v4 4) (v5 5) (v6 6)
        (v7 7) (v8 8) (v9 9) (v10 10) (v11 11) (v12 12))
    (lambda () (+ v1 v2 v3 v4 v5 v6 v7 v8 v9 v10 v11 v12))))
(define cl12 (make-12-uv))
(define r-12-before (cl12))
(define r-12-v12 (local-eval 'v12 (procedure-environment cl12)))
(local-eval '(set! v12 100) (procedure-environment cl12))
(define r-12-after (cl12))

;; 3. Rebound for-each / map cold fallback captures enclosing lexical environment
(define mod-fe
  (let ((m (make-module 31 (list (resolve-interface '(guile))))))
    (set-module-name! m '(r5-fe-mod))
    m))
(eval '(define saved-fe #f) mod-fe)
(eval '(define saved-map #f) mod-fe)
(eval '(define (run-fe lst)
         (let ((secret 42) (acc 0))
           (for-each (lambda (x) (set! acc (+ acc x))) lst)
           acc))
      mod-fe)
(eval '(define (run-map lst)
         (let ((tag 'ok-tag))
           (map (lambda (x) (+ x 1)) lst)))
      mod-fe)
(eval '(run-fe '()) mod-fe)
(eval '(run-map '()) mod-fe)
(let ((orig-fe for-each) (orig-map map))
  (dynamic-wind
    (lambda ()
      (set! for-each (lambda (fn lst) (eval (list 'set! 'saved-fe (list 'quote fn)) mod-fe)))
      (set! map (lambda (fn lst) (eval (list 'set! 'saved-map (list 'quote fn)) mod-fe))))
    (lambda ()
      (eval '(run-fe '(1 2 3)) mod-fe)
      (eval '(run-map '(1 2 3)) mod-fe))
    (lambda ()
      (set! for-each orig-fe)
      (set! map orig-map))))
(define r-fe-secret
  (catch #t
    (lambda () (local-eval 'secret (procedure-environment (eval 'saved-fe mod-fe))))
    (lambda (k . a) k)))
(define r-map-tag
  (catch #t
    (lambda () (local-eval 'tag (procedure-environment (eval 'saved-map mod-fe))))
    (lambda (k . a) k)))

;; 4. case with GOOPS eqv? on <=8 vs >8 datums (symbols and fixnums), warmed for JIT
(define-class <r5-tag> ()
  (val #:init-keyword #:val #:accessor r5-val))
(define-method (eqv? (a <r5-tag>) (b <symbol>))
  (eq? (r5-val a) b))
(define-method (eqv? (a <r5-tag>) (b <integer>))
  (eqv? (r5-val a) b))

(define (case-sym-1 x)
  (case x ((foo) 'hit) (else 'miss)))
(define (case-sym-4 x)
  (case x ((a b foo c) 'hit) (else 'miss)))
(define (case-sym-9 x)
  (case x ((a b c d e f g h foo) 'hit) (else 'miss)))
(define (case-int-1 x)
  (case x ((42) 'hit) (else 'miss)))
(define (case-int-9 x)
  (case x ((1 2 3 4 5 6 7 8 42) 'hit) (else 'miss)))

(let lp ((i 0))
  (if (< i 80)
      (begin
        (case-sym-1 'foo)
        (case-sym-4 'foo)
        (case-sym-9 'foo)
        (case-int-1 42)
        (case-int-9 42)
        (lp (+ i 1)))))

(define ts (make <r5-tag> #:val 'foo))
(define ti (make <r5-tag> #:val 42))
(define r-case
  (list (case-sym-1 ts) (case-sym-4 ts) (case-sym-9 ts)
        (case-int-1 ti) (case-int-9 ti)))

(write
  (list
    (list 'noncompact-env r-rest-call r-rest-env r-7-env r-rest-after-set r-7-after-set)
    (list 'compact-12uv r-12-before r-12-v12 r-12-after)
    (list 'rebound-desugar r-fe-secret r-map-tag)
    (list 'case-goops-eqv r-case)))
(newline)
