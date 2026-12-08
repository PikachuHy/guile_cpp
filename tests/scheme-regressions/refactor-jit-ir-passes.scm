;; Stage 4 Regression: Typed JIT Mid-End IR + All 4 Passes (CFG Type Prop, LICM, DCE/Unbox, Verifier)

;; 1. Pass 1: CFG diamond type propagation & edge-sensitive predicate refinement
(define vt-pt (make-vtable "pwpw"))
(define (make-pt x y) (make-struct vt-pt 0 x y))
(define (pt? o) (and (struct? o) (eq? (struct-vtable o) vt-pt)))
(define (pt-x o) (if (eq? (struct-vtable o) vt-pt) (struct-ref o 0) (error "bad")))
(define (pt-y o) (if (eq? (struct-vtable o) vt-pt) (struct-ref o 1) (error "bad")))

(define (ir-pass1-cfg xs)
  (let lp ((cur xs) (acc 0))
    (if (null? cur)
        acc
        (let ((e (car cur)))
          (let ((d (cond
                     ((pt? e) (+ (pt-x e) (pt-y e)))
                     ((pair? e) (+ (car e) (cdr e)))
                     ((vector? e) (+ (vector-ref e 0) (vector-length e)))
                     ((string? e) (string-length e))
                     (else 1))))
            (lp (cdr cur) (+ acc d)))))))

(define r-pass1
  (let ((data (list (make-pt 3 4) (cons 10 20) (vector 5 6 7) "hello" #f)))
    (let lp ((i 0) (last 0))
      (if (= i 40) last (lp (+ i 1) (ir-pass1-cfg data))))))

;; 2. Pass 2: LICM preheader guard hoisting + mid-loop primitive rebind deopt safety
(define (ir-pass2-licm n v trigger?)
  (let ((orig-vr vector-ref))
    (dynamic-wind
      (lambda () #f)
      (lambda ()
        (let lp ((i 0) (acc 0))
          (if (= i n)
              acc
              (begin
                (if (and trigger? (= i 20))
                    (set! vector-ref (lambda (vec idx) (+ (orig-vr vec idx) 10))))
                (lp (+ i 1) (+ acc (vector-ref v (remainder i 4))))))))
      (lambda () (set! vector-ref orig-vr)))))

(define r-pass2
  (let ((v (vector 1 2 3 4)))
    (list (ir-pass2-licm 40 v #f)
          (ir-pass2-licm 40 v #t)
          (ir-pass2-licm 40 v #f))))

;; 3. Pass 3: DCE + Unboxed Double D1..D7 expression pipeline (arith, NaN, -0.0, cmp, bignum overflow)
(define (ir-pass3-fp n x0 y0)
  (let lp ((i 0) (acc 0.0) (x x0) (y y0) (lt-hits 0))
    (if (= i n)
        (list acc lt-hits)
        (let* ((a (+ (* x 1.25) (* y 0.5)))
               (b (- (* y 0.75) (* x 0.25)))
               (diff (- a b))
               (cmp (< (+ a 0.0) (+ b 10.0))))
          (lp (+ i 1) (+ acc diff) (+ x 0.125) (- y 0.0625)
              (+ lt-hits (if cmp 1 0)))))))

(define (ir-pass3-nan-negzero x)
  (let ((s (+ (* x 1.0) -0.0)))
    (list (< (+ x 1.0) (+ x 2.0))
          (<= (+ x 1.0) (+ x 1.0))
          (> (+ x 2.0) (+ x 1.0))
          (>= (+ x 1.0) (+ x 1.0))
          (= (+ x 1.0) (+ x 1.0))
          (eqv? s -0.0))))

(define r-pass3-fp (ir-pass3-fp 100 1.5 -2.5))
(define r-pass3-nan
  (let lp ((i 0))
    (if (< i 30)
        (begin (ir-pass3-nan-negzero 1.0) (lp (+ i 1)))
        (list (ir-pass3-nan-negzero -0.0)
              (ir-pass3-nan-negzero +nan.0)))))

;; 4. Fixnum overflow to bignum mid-loop with Pass 1/2/3 active
(define (ir-pass3-overflow n start)
  (let lp ((i 0) (acc start))
    (if (= i n) acc (lp (+ i 1) (+ acc 2)))))

(define r-pass3-ovf
  (list (ir-pass3-overflow 30 0)
        (ir-pass3-overflow 6 2305843009213693948)))

;; 5. Pass 2 LICM: InvariantGlobalLoad & InvariantUpvalLoad (both immutable & boxed upvals + GC in loop)
(define *licm-global-mul* 3)
(define *licm-global-pair* (cons 10 20))

(define (ir-pass2-hoist-global n)
  (let lp ((i 0) (acc 0) (trash '()))
    (if (= i n)
        (+ acc (length trash))
        (lp (+ i 1)
            (+ acc (* i *licm-global-mul*) (car *licm-global-pair*))
            (cons i trash)))))

(define (make-hoist-upval-tester factor0)
  (let ((imm-bias 7)
        (box-factor factor0))
    (cons
      (lambda (n)
        (let lp ((i 0) (acc 0) (trash '()))
          (if (= i n)
              (+ acc (length trash))
              (lp (+ i 1)
                  (+ acc (* i box-factor) imm-bias)
                  (cons (cons i imm-bias) trash)))))
      (lambda (new-f) (set! box-factor new-f)))))

(define r-pass2-hoist-loads
  (let* ((a (ir-pass2-hoist-global 50))
         (_ (set! *licm-global-mul* 5))
         (b (ir-pass2-hoist-global 50))
         (uv (make-hoist-upval-tester 2))
         (fn (car uv))
         (setter (cdr uv))
         (c (fn 50))
         (_ (setter 4))
         (d (fn 50)))
    (list a b c d)))

(write (list r-pass1 r-pass2 r-pass3-fp r-pass3-nan r-pass3-ovf r-pass2-hoist-loads))
(newline)
