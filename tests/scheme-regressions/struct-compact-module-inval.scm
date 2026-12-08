;; Round 7 regression test:
;; 1. CompactStruct OOB read/write via struct_class_flags (set-object-procedure! / object-procedure)
;; 2. CompactStruct OOB read via bc_vm_loop L_CALL / L_TAIL_CALL (calling a CompactStruct as a procedure)
;; 3. set-module-uses! / set-module-obarray! / set-module-binder! must invalidate JIT & fast_sym_epoch

(use-modules (srfi srfi-9))

;; 1 & 2. Allocate CompactStruct `s` immediately followed in BumpArena by structs filled with -1
;;        so offsets +136..+192 past `s` land inside adjacent bump objects with all CLASSF_* bits set!
(define-record-type <r7-box>
  (make-r7-box a)
  r7-box?
  (a r7-box-a))

(define-record-type <r7-pad>
  (make-r7-pad a b c d e f g h)
  r7-pad?
  (a r7-pad-a) (b r7-pad-b) (c r7-pad-c) (d r7-pad-d)
  (e r7-pad-e) (f r7-pad-f) (g r7-pad-g) (h r7-pad-h))

(define (make-probe)
  (let* ((s (make-r7-box 123))
         (p1 (make-r7-pad -1 -1 -1 -1 -1 -1 -1 -1))
         (p2 (make-r7-pad -1 -1 -1 -1 -1 -1 -1 -1)))
    (list s p1 p2)))

(define probe (make-probe))
(define s-rec (car probe))
(define pad1 (cadr probe))
(define pad2 (caddr probe))

;; Calling object-procedure / set-object-procedure! on a plain CompactStruct MUST throw wrong-type-arg
;; and MUST NOT corrupt adjacent pad1/pad2!
(define r-obj-proc
  (catch 'wrong-type-arg
    (lambda () (object-procedure s-rec))
    (lambda (k . a) k)))
(define r-set-obj-proc
  (catch 'wrong-type-arg
    (lambda () (set-object-procedure! s-rec (lambda (x) x)))
    (lambda (k . a) k)))
(define r-pads-intact
  (and (eqv? (r7-pad-a pad1) -1) (eqv? (r7-pad-b pad1) -1) (eqv? (r7-pad-c pad1) -1) (eqv? (r7-pad-d pad1) -1)
       (eqv? (r7-pad-e pad1) -1) (eqv? (r7-pad-f pad1) -1) (eqv? (r7-pad-g pad1) -1) (eqv? (r7-pad-h pad1) -1)
       (eqv? (r7-pad-a pad2) -1) (eqv? (r7-pad-b pad2) -1) (eqv? (r7-pad-c pad2) -1) (eqv? (r7-pad-d pad2) -1)
       (eqv? (r7-pad-e pad2) -1) (eqv? (r7-pad-f pad2) -1) (eqv? (r7-pad-g pad2) -1) (eqv? (r7-pad-h pad2) -1)))

;; Calling a CompactStruct in both non-tail and tail position MUST throw wrong-type-arg
(define (call-nontail fn x)
  (let ((v (fn x))) v))
(define (call-tail fn x)
  (fn x))
(define r-call-nontail
  (catch #t
    (lambda () (call-nontail s-rec 42))
    (lambda (k . a) k)))
(define r-call-tail
  (catch #t
    (lambda () (call-tail s-rec 42))
    (lambda (k . a) k)))

;; 3a. set-module-uses! must invalidate JIT & fast_sym_epoch
(define mod-a
  (let ((m (make-module 31 (list (resolve-interface '(guile))))))
    (set-module-name! m '(r7-mod-a))
    m))
(eval '(define (compute x) (+ x 10)) mod-a)
(eval '(define (my-car p) (car p)) mod-a)

(define mod-b
  (let ((m (make-module 31 (list (resolve-interface '(guile))))))
    (set-module-name! m '(r7-mod-b))
    m))
(eval '(define (compute x) (+ x 1000)) mod-b)
(eval '(define (car p) 'shadowed-from-mod-b) mod-b)

(define mod-client
  (let ((m (make-module 31 (list mod-a (resolve-interface '(guile))))))
    (set-module-name! m '(r7-mod-client))
    m))
(eval '(define (run-client x p) (cons (compute x) (car p))) mod-client)
(define f-client (eval 'run-client mod-client))
(let lp ((i 0)) (if (< i 80) (begin (f-client 5 '(1 . 2)) (lp (+ i 1)))))
(define r-uses-before (f-client 5 '(1 . 2)))
(set-module-uses! mod-client (list mod-b (resolve-interface '(guile))))
(define r-uses-after (f-client 5 '(1 . 2)))

;; 3b. set-module-obarray! must invalidate JIT & fast_sym_epoch
(define mod-ob
  (let ((m (make-module 31 (list (resolve-interface '(guile))))))
    (set-module-name! m '(r7-mod-ob))
    m))
(eval '(define (val-fn x) (+ x 1)) mod-ob)
(eval '(define (use-val x) (val-fn x)) mod-ob)
(define f-ob (eval 'use-val mod-ob))
(let lp ((i 0)) (if (< i 80) (begin (f-ob 5) (lp (+ i 1)))))
(define r-ob-before (f-ob 5))
(define fresh-ob (make-hash-table 31))
(hashq-set! fresh-ob 'val-fn (make-variable (lambda (x) (+ x 500))))
(set-module-obarray! mod-ob fresh-ob)
(define r-ob-after (f-ob 5))

(write
  (list
    (list 'compact-oob r-obj-proc r-set-obj-proc r-pads-intact r-call-nontail r-call-tail)
    (list 'mod-uses r-uses-before r-uses-after)
    (list 'mod-obarray r-ob-before r-ob-after)))
(newline)
