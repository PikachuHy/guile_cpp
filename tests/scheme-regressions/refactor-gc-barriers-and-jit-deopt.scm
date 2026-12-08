;; Regression Suite: Refactoring 4 & 2 — Generational Write Barriers across
;; Encapsulated Obj Types (ClosureObj, StructObj, WeakVectorObj, GOOPS operator/modify)
;; and JIT Pure vs Side-Effect Deopt Soundness.
(use-modules (oop goops) (ice-9 weak-vector))

;; Helper to force nursery minor GCs via high-churn pair allocation
(define (churn-nursery n)
  (let lp ((i 0) (acc 0))
    (if (< i n)
        (let ((p (cons i (+ i 1))))
          (lp (+ i 1) (+ acc (car p))))
        acc)))

;; 1. Old-gen non-compact ClosureObj (>8 upvals AND rest-arg <=8 upvals)
;;    capturing freshly bump-allocated nursery PairObjs & CompactClosures!
(let ()
  (define (make-big-env-closures)
    (let ((p1 (cons 1 10)) (p2 (cons 2 20)) (p3 (cons 3 30))
          (p4 (cons 4 40)) (p5 (cons 5 50)) (p6 (cons 6 60))
          (p7 (cons 7 70)) (p8 (cons 8 80)) (p9 (cons 9 90))
          (cc (lambda (x) (+ x 100))))
      (list
       ;; >8 upvals -> VectorObj upvals on old-gen ClosureObj
       (lambda () (+ (car p1) (car p2) (car p3) (car p4) (car p5)
                     (car p6) (car p7) (car p8) (car p9) (cc 5)))
       ;; has_rest + <=8 upvals -> inline_upvals on old-gen ClosureObj
       (lambda args (+ (cdr p1) (cdr p2) (cc (length args)))))))
  (let ((fns (make-big-env-closures)))
    (churn-nursery 4000)
    (gc)
    (write (list 'closure-upval-wb ((car fns)) ((cadr fns) 'a 'b 'c)))
    (newline)))

;; 2. make-struct storing freshly allocated nursery pairs into fixed 'pw and tail 'pW slots
(let* ((vt (make-vtable-vtable "pw" 0))
       (svt (make-struct vt 0 (make-struct-layout "pwpW"))))
  (define (build-s)
    (make-struct svt 2 (cons 'fixed 1) (cons 't0 2) (cons 't1 3)))
  (let ((s (build-s)))
    (churn-nursery 4000)
    (gc)
    (write (list 'struct-init-wb (struct-ref s 0) (struct-ref s 2) (struct-ref s 3)))
    (newline)))

;; 3. set-object-procedure! on existing old-gen operator class storing nursery CompactClosure
(define-class <wb-op-cls> () #:metaclass <operator-class>)
(let ()
  (gc) ;; ensure <wb-op-cls> is tenured in old-gen
  (let ((k 42))
    (set-object-procedure! <wb-op-cls> (lambda (self x) (+ x k))))
  (churn-nursery 4000)
  (gc)
  (let ((inst (make <wb-op-cls>)))
    (write (list 'op-proc-wb (inst 8)))
    (newline)))

;; 4. %set-object-setter! on existing old-gen GOOPS operator-with-setter class storing nursery CompactClosure
(define-class <wb-op-set-cls> () #:metaclass <operator-with-setter-class>)
(let ((box (cons 0 0)))
  (gc)
  (let ((delta 100))
    (set-object-procedure! <wb-op-set-cls> (lambda (self) (car box)))
    ((@@ (oop goops) %set-object-setter!) <wb-op-set-cls> (lambda (v) (set-car! box (+ v delta)))))
  (churn-nursery 4000)
  (gc)
  (let ((inst (make <wb-op-set-cls>)))
    (set! (inst) 7)
    (write (list 'op-setter-wb (inst)))
    (newline)))

;; 5. %modify-instance swapping vtable + slots across generations & weak-vector init barriers
(define-class <wb-a> () (x #:init-keyword #:x #:accessor wb-x))
(define-class <wb-b> () (x #:init-keyword #:x #:accessor wb-x))
(let ()
  (let ((a (make <wb-a> #:x (cons 'old-a 1))))
    (gc)
    (let ((b (make <wb-b> #:x (cons 'young-b 2))))
      ((@@ (oop goops) %modify-instance) a b)
      (churn-nursery 4000)
      (gc)
      ;; Also test weak-vector & list->weak-vector with nursery pairs kept alive
      (let* ((keep1 (cons 'wk1 11))
             (keep2 (cons 'wk2 22))
             (wv1 (weak-vector keep1 keep2))
             (wv2 (list->weak-vector (list keep1 keep2))))
        (churn-nursery 4000)
        (gc)
        (write (list 'modify-and-wvec-wb
                     (wb-x a) (wb-x b)
                     (vector-ref wv1 0) (vector-ref wv2 1)))
        (newline)))))

;; 6. JIT pure vs side-effecting deopt soundness (OP_VEC_SET & OP_MAKE_VEC side-effect flags)
(let ((log (cons 0 0)))
  (define (mut-vec-then-add v i x)
    (vector-set! v i (+ (vector-ref v i) 1))
    (+ (vector-ref v i) x))
  (let ((v (vector 0 0)))
    (let lp ((i 0))
      (if (< i 600)
          (begin (mut-vec-then-add v 0 1) (lp (+ i 1)))))
    (vector-set! v 0 10)
    ;; Trigger flonum OSR side-exit deopt AFTER vector-set! — must NOT replay vector-set!
    (let ((r (mut-vec-then-add v 0 0.5)))
      (write (list 'jit-vecset-deopt r (vector-ref v 0)))
      (newline))))
