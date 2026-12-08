;; Regression test: SRFI-9 CompactStruct inline JIT ops (RecordPred/Ref/Set/Ctor)
;; with GC write barriers, >8-field full StructObj, >8-upval CompactClosure (up to 40 upvals),
;; has_rest JIT closures, and side-effecting ARM64 FP arithmetic (+, -, *, /, multi-arg +).
(use-modules (srfi srfi-9))

;; 1. CompactStruct (<= 8 fields) + OLD->YOUNG write barrier + SlotType::StructRtd propagation
(define-record-type <node>
  (make-node tag val left right meta)
  node?
  (tag node-tag)
  (val node-val set-node-val!)
  (left node-left set-node-left!)
  (right node-right set-node-right!)
  (meta node-meta set-node-meta!))

(define (build-and-mutate n)
  (let ((roots (make-vector n #f)))
    ;; Allocate CompactStructs and force Minor/Major GC to tenure them
    (do ((i 0 (+ i 1))) ((= i n))
      (vector-set! roots i (make-node 'leaf i #f #f '())))
    (gc)
    ;; Now mutate tenured CompactStructs with freshly allocated young pairs!
    (do ((i 0 (+ i 1))) ((= i n))
      (let ((nd (vector-ref roots i)))
        (if (node? nd)
            (begin
              (set-node-val! nd (+ (node-val nd) 10))
              (set-node-meta! nd (list 'm i (* i 2))))
            (error "expected node"))))
    ;; Trigger another Minor + Major GC to verify write barriers kept young pairs alive!
    (do ((k 0 (+ k 1))) ((= k 20000))
      (cons k (cons k '())))
    (gc)
    (let ((sum 0))
      (do ((i 0 (+ i 1))) ((= i n))
        (let ((nd (vector-ref roots i)))
          (set! sum (+ sum (node-val nd) (caddr (node-meta nd))))))
      sum)))

(write (build-and-mutate 200)) (newline)

;; 2. >8-field StructObj (overflow slots)
(define-record-type <wide>
  (make-wide f0 f1 f2 f3 f4 f5 f6 f7 f8 f9)
  wide?
  (f0 wide-f0) (f1 wide-f1) (f2 wide-f2) (f3 wide-f3) (f4 wide-f4)
  (f5 wide-f5) (f6 wide-f6) (f7 wide-f7) (f8 wide-f8 set-wide-f8!) (f9 wide-f9 set-wide-f9!))

(let ((s 0))
  (do ((i 0 (+ i 1))) ((= i 120))
    (let ((w (make-wide i (+ i 1) (+ i 2) (+ i 3) (+ i 4)
                        (+ i 5) (+ i 6) (+ i 7) (+ i 8) (+ i 9))))
      (set-wide-f8! w (* i 3))
      (set-wide-f9! w (cons i '()))
      (set! s (+ s (wide-f0 w) (wide-f8 w) (car (wide-f9 w))))))
  (write s) (newline))

;; 3. Large CompactClosure (>24 upvalues, testing COMPACT_UPVAL_CAP=128 in JIT & VM)
(define (make-big-upval-adder base)
  (let ((v0 (+ base 0)) (v1 (+ base 1)) (v2 (+ base 2)) (v3 (+ base 3))
        (v4 (+ base 4)) (v5 (+ base 5)) (v6 (+ base 6)) (v7 (+ base 7))
        (v8 (+ base 8)) (v9 (+ base 9)) (v10 (+ base 10)) (v11 (+ base 11))
        (v12 (+ base 12)) (v13 (+ base 13)) (v14 (+ base 14)) (v15 (+ base 15))
        (v16 (+ base 16)) (v17 (+ base 17)) (v18 (+ base 18)) (v19 (+ base 19))
        (v20 (+ base 20)) (v21 (+ base 21)) (v22 (+ base 22)) (v23 (+ base 23))
        (v24 (+ base 24)) (v25 (+ base 25)) (v26 (+ base 26)) (v27 (+ base 27))
        (v28 (+ base 28)) (v29 (+ base 29)) (v30 (+ base 30)) (v31 (+ base 31)))
    (lambda (x)
      (+ x v0 v1 v2 v3 v4 v5 v6 v7 v8 v9 v10 v11 v12 v13 v14 v15
           v16 v17 v18 v19 v20 v21 v22 v23 v24 v25 v26 v27 v28 v29 v30 v31))))

(let ((tot 0))
  (do ((i 0 (+ i 1))) ((= i 120))
    (let ((fn (make-big-upval-adder 1)))
      (set! tot (+ tot (fn i)))))
  (write tot) (newline))

;; 4. has_rest JIT closures (0, 1, 3 rest args)
(define (var-sum a . rest)
  (let loop ((xs rest) (s a))
    (if (null? xs) s (loop (cdr xs) (+ s (car xs))))))

(let ((s 0))
  (do ((i 0 (+ i 1))) ((= i 120))
    (set! s (+ s (var-sum 1) (var-sum 1 2) (var-sum 1 2 3 4))))
  (write s) (newline))

;; 5. Side-effecting FP arithmetic (+, -, *, /, multi-arg +) — spectral-norm regression
(define (se-fp-loop n)
  (let ((vec (make-vector n 1.0))
        (acc 0.0))
    (do ((i 0 (+ i 1))) ((= i n))
      (let* ((d (+ (* i 1.0) (* i 0.5) 1.0))
             (q (/ 1.0 d))
             (v (- (* q (vector-ref vec i)) 0.0)))
        (vector-set! vec i v)
        (set! acc (+ acc v))))
    (inexact->exact (round (* acc 10000.0)))))

(write (se-fp-loop 200)) (newline)
