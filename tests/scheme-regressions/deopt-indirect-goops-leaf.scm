;; Round 2 adversarial review regression test:
;; 1) Indirect call to hashq-set! mutating module obarray (ReboundSyncGuard fast_sym_epoch)
;; 2) apply hashq-set! mutating module obarray (ReboundSyncGuard fast_sym_epoch)
;; 3) Pure JIT function calling hash-ref with GOOPS equal? method must not replay on bailout
;; 4) Pure JIT function calling memv with GOOPS eqv? method must not replay on bailout
;; 5) Indirect has_rest closure call with >6 args + GC zeal + zombie cluster deopt

(use-modules (oop goops))

;; --- Test 1: indirect call to hashq-set! shadowing car ---
(define (test-indirect-ob setter ht p var)
  (let ((a (car p)))
    (setter ht 'car var)
    (cons a (car p))))

(let ((ob (module-obarray (current-module)))
      (dummy (make-hash-table)))
  (let lp ((i 0))
    (if (< i 50)
        (begin (test-indirect-ob hashq-set! dummy '(10 . 20) 0) (lp (+ i 1)))))
  (let ((r (test-indirect-ob hashq-set! ob '(10 . 20) (make-variable (lambda (x) 888)))))
    (hashq-remove! ob 'car)
    (write (list 'indirect-ob r))
    (newline)))

;; --- Test 2: apply hashq-set! shadowing car ---
(define (test-apply-ob ht p var)
  (let ((a (car p)))
    (apply hashq-set! ht 'car (list var))
    (cons a (car p))))

(let ((ob (module-obarray (current-module)))
      (dummy (make-hash-table)))
  (let lp ((i 0))
    (if (< i 50)
        (begin (test-apply-ob dummy '(10 . 20) 0) (lp (+ i 1)))))
  (let ((r (test-apply-ob ob '(10 . 20) (make-variable (lambda (x) 999)))))
    (hashq-remove! ob 'car)
    (write (list 'apply-ob r))
    (newline)))

;; --- Test 3 & 4: GOOPS equal? in hash-ref & GOOPS eqv? in memv must not replay ---
(define-class <box-num> ()
  (v #:init-keyword #:v #:getter box-v))

(define *eq-cnt* 0)
(define *eqv-cnt* 0)

(define-method (equal? (a <box-num>) (b <box-num>))
  (set! *eq-cnt* (+ *eq-cnt* 1))
  (= (box-v a) (box-v b)))

(define-method (eqv? (a <box-num>) (b <box-num>))
  (set! *eqv-cnt* (+ *eqv-cnt* 1))
  (= (box-v a) (box-v b)))

(define (pure-hr ht k x)
  (let ((r (hash-ref ht k)))
    (list r (+ x 1))))

(define (pure-mv k lst x)
  (let ((r (memv k lst)))
    (list (if r #t #f) (+ x 1))))

(let ((ht (make-hash-table))
      (b1 (make <box-num> #:v 7))
      (b2 (make <box-num> #:v 7)))
  (hash-set! ht b1 'found)
  (let lp ((i 0))
    (if (< i 50)
        (begin
          (pure-hr (make-hash-table) 'a 1)
          (pure-mv 1 '(1 2) 1)
          (lp (+ i 1)))))
  (set! *eq-cnt* 0)
  (let ((r1 (pure-hr ht b2 1000000000000000000000)))
    (write (list 'goops-hr *eq-cnt* r1))
    (newline))
  (set! *eqv-cnt* 0)
  (let ((r2 (pure-mv b2 (list b1) 1000000000000000000000)))
    (write (list 'goops-mv *eqv-cnt* r2))
    (newline)))

;; --- Test 5: indirect has_rest closure with 8 args + self-invalidating deopt ---
(define (varfn a b . rest)
  (list a b (length rest) (car rest) (car (reverse rest))))

(define (call-varfn f x)
  (f x (+ x 1) (cons x 1) (cons x 2) (cons x 3) (cons x 4) (cons x 5) (cons x 6)))

(let lp ((i 0) (last #f))
  (if (= i 80)
      (begin (write (list 'varfn last)) (newline))
      (lp (+ i 1) (call-varfn varfn i))))

;; Zombie cluster deopt after self-redefinition + GC
(define *z-flag* #f)
(define (zombie-deopt x)
  (if *z-flag*
      (begin
        (set! zombie-deopt (lambda (y) (+ y 100)))
        (gc)
        (+ x 1000000000000000000000))
      (+ x 1)))

(let lp ((i 0))
  (if (< i 50)
      (begin (zombie-deopt i) (lp (+ i 1)))))
(set! *z-flag* #t)
(write (list 'zombie (zombie-deopt 5)))
(newline)
