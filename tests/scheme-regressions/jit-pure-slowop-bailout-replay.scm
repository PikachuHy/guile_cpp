;; Round 100: Pure (se=0) JIT functions using slow_op_stubs without a deopt_id
;; (OP_STRING_EQ, OP_HASHQ_REF, OP_HASH_REF, etc.) can return JIT_DEOPT -> JIT_BAILOUT.
;; They must set used_bailout = true (bc->jit_can_bailout = true) so side-effecting
;; callers never direct-tail-call them and replay outer side effects on bailout.

(use-modules (oop goops))

(define-class <r100-box> ()
  (v #:init-keyword #:v #:getter r100-box-v))
(define-method (equal? (a <r100-box>) (b <r100-box>))
  (= (r100-box-v a) (r100-box-v b)))

(define ht-eq (make-hash-table 16))
(hash-set! ht-eq (make <r100-box> #:v 7) 'found-box)

(define ht-q (make-hash-table 16))
(hashq-set! ht-q 'k 123)

;; Pure (se=0) leaf functions using slow_op_stubs with did == -1
(define (r100-streq a b) (string=? a b))
(define (r100-hqref t k) (hashq-ref t k))
(define (r100-href t k) (hash-ref t k))

;; Warm up pure functions FIRST so they compile as se=0
(let lp ((i 0))
  (if (< i 200)
      (begin
        (r100-streq "a" "a")
        (r100-hqref ht-q 'k)
        (lp (+ i 1)))))

;; Side-effecting callers that tail-call the pure functions (ExternalJit & Indirect)
(define cnt1 0)
(define (r100-call-streq a b)
  (set! cnt1 (+ cnt1 1))
  (r100-streq a b))

(define cnt2 0)
(define (r100-call-hqref t k)
  (set! cnt2 (+ cnt2 1))
  (r100-hqref t k))

(define cnt3 0)
(define (r100-call-href t k)
  (set! cnt3 (+ cnt3 1))
  (r100-href t k))

(define cnt4 0)
(define (r100-call-ind f a b)
  (set! cnt4 (+ cnt4 1))
  (f a b))

;; Warm up side-effecting callers into ARM64 JIT
(let lp ((i 0))
  (if (< i 200)
      (begin
        (r100-call-streq "a" "a")
        (r100-call-hqref ht-q 'k)
        (r100-call-ind r100-streq "a" "a")
        (lp (+ i 1)))))

;; Case 1: ExternalJit tail call to OP_STRING_EQ with invalid args
(set! cnt1 0)
(define r1 (catch #t (lambda () (r100-call-streq 1 2)) (lambda (k . _) k)))

;; Case 2: ExternalJit tail call to OP_HASHQ_REF with non-hashtable
(set! cnt2 0)
(define r2 (catch #t (lambda () (r100-call-hqref 99 'k)) (lambda (k . _) k)))

;; Case 3: Warm up r100-href and r100-call-href (non-throwing GOOPS equal? lookup!)
(let lp ((i 0))
  (if (< i 200)
      (begin
        (r100-href ht-eq (make <r100-box> #:v 7))
        (r100-call-href ht-eq (make <r100-box> #:v 7))
        (lp (+ i 1)))))
(set! cnt3 0)
(define r3 (r100-call-href ht-eq (make <r100-box> #:v 7)))

;; Case 4: Indirect tail call to pure OP_STRING_EQ with invalid args
(set! cnt4 0)
(define r4 (catch #t (lambda () (r100-call-ind r100-streq 1 2)) (lambda (k . _) k)))

(write (list (list cnt1 r1)
             (list cnt2 r2)
             (list cnt3 r3)
             (list cnt4 r4)))
(newline)
