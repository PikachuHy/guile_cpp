;; Round 4 regression test:
;; 1. hash-clear! on a module obarray must invalidate fast_sym_epoch & JIT caches
;; 2. 1+ / 1- must deopt when GOOPS + / - primitive-generic is active (no pure-JIT replay / stale guards)
;; 3. string-append/shared reports its own subr name on error and shares a lone non-empty string
;; 4. append! and concatenate! validate non-last lists before mutating earlier lists
;; 5. 1-arg gcd rejects non-integers (fractions, non-integer floats, inf, nan) while preserving integer-valued reals

(use-modules (oop goops) (srfi srfi-1))

;; 1a. hash-clear! removing a binding called directly via JIT cluster
(define mod-clear
  (let ((m (make-module 31 (list (resolve-interface '(guile))))))
    (set-module-name! m '(r4-clear-mod))
    m))
(eval '(define (target-fn x) (+ x 10)) mod-clear)
(eval '(define (caller-fn x) (target-fn x)) mod-clear)
(define f-clear (eval 'caller-fn mod-clear))
(let lp ((i 0)) (if (< i 80) (begin (f-clear 5) (lp (+ i 1)))))
(define r-clear-before (f-clear 5))
(hash-clear! (module-obarray mod-clear))
(define r-clear-after
  (catch 'unbound-variable
    (lambda () (f-clear 5))
    (lambda (k . args) k)))

;; 1b. hash-clear! called inside a JIT-compiled function on its own module obarray
(define mod-clear2
  (let ((m (make-module 31 (list (resolve-interface '(guile))))))
    (set-module-name! m '(r4-clear-mod2))
    m))
(eval '(define (helper x) (+ x 1)) mod-clear2)
(eval '(define (do-both m x)
         (let ((a (helper x)))
           (if m (hash-clear! (module-obarray m)))
           (cons a (catch 'unbound-variable
                     (lambda () (helper x))
                     (lambda (k . args) k)))))
      mod-clear2)
(define f-clear2 (eval 'do-both mod-clear2))
(let lp ((i 0)) (if (< i 80) (begin (f-clear2 #f 5) (lp (+ i 1)))))
(define r-clear-in-jit (f-clear2 mod-clear2 5))

;; 2. 1+ and 1- with GOOPS + / - generic methods inside JIT (pure replay + mutation guard)
(define-class <r4-box> ()
  (val #:init-keyword #:val #:accessor r4-val))
(define plus-calls 0)
(define minus-calls 0)
(define-method (+ (a <r4-box>) (b <integer>))
  (set! plus-calls (+ plus-calls 1))
  (+ (r4-val a) b))
(define-method (- (a <r4-box>) (b <integer>))
  (set! minus-calls (+ minus-calls 1))
  (- (r4-val a) b))

(define my-1+ 1+)
(define my-1- 1-)
(define (pure-1plus-then-err x trigger)
  (let ((v (my-1+ x)))
    (if trigger (car 42) v)))
(define (pure-1minus-then-err x trigger)
  (let ((v (my-1- x)))
    (if trigger (car 42) v)))

(let lp ((i 0))
  (if (< i 80)
      (begin
        (pure-1plus-then-err 10 #f)
        (pure-1minus-then-err 10 #f)
        (lp (+ i 1)))))

(define bx (make <r4-box> #:val 20))
(set! plus-calls 0)
(define r-1p-ok (pure-1plus-then-err bx #f))
(set! plus-calls 0)
(define r-1p-err
  (catch 'wrong-type-arg
    (lambda () (pure-1plus-then-err bx #t))
    (lambda (k . a) k)))
(define r-1p-cnt plus-calls)

(set! minus-calls 0)
(define r-1m-ok (pure-1minus-then-err bx #f))
(set! minus-calls 0)
(define r-1m-err
  (catch 'wrong-type-arg
    (lambda () (pure-1minus-then-err bx #t))
    (lambda (k . a) k)))
(define r-1m-cnt minus-calls)

;; 3. string-append/shared error subr name & sharing
(define r-sas-subr
  (catch 'wrong-type-arg
    (lambda () (string-append/shared "a" 123))
    (lambda (k subr . rest) subr)))
(define s-orig (string-copy "hello"))
(define r-sas-eq1 (eq? s-orig (string-append/shared s-orig)))
(define r-sas-eq2 (eq? s-orig (string-append/shared "" s-orig "")))

;; 4. append! and concatenate! must not corrupt earlier list on invalid non-last arg
(define a-app (list 1 2))
(define r-app-err
  (catch 'wrong-type-arg
    (lambda () (append! a-app 42 '()))
    (lambda (k . a) k)))
(define r-app-intact (equal? a-app '(1 2)))

(define a-cat (list 1 2))
(define r-cat-err
  (catch 'wrong-type-arg
    (lambda () (concatenate! (list a-cat 42 '())))
    (lambda (k . a) k)))
(define r-cat-intact (equal? a-cat '(1 2)))

;; 5. 1-arg gcd matches GNU Guile 1.8.8 (abs of any real, rejects non-real complex)
(define (try-gcd x)
  (catch 'wrong-type-arg
    (lambda () (gcd x))
    (lambda (k . a) k)))
(define r-gcd (map try-gcd (list -6 6.0 -6.0 1/2 1.5 +inf.0 1+2i)))

(write
  (list
    (list 'clear-jit r-clear-before r-clear-after)
    (list 'clear-in-jit r-clear-in-jit)
    (list 'goops-1plus r-1p-ok r-1p-err r-1p-cnt)
    (list 'goops-1minus r-1m-ok r-1m-err r-1m-cnt)
    (list 'sas r-sas-subr r-sas-eq1 r-sas-eq2)
    (list 'append! r-app-err r-app-intact)
    (list 'concatenate! r-cat-err r-cat-intact)
    (list 'gcd1 r-gcd)))
(newline)
