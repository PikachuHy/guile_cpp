;; Reproduces: Missing generational GC write barriers across C++ primitives & GOOPS
;;             plus unpruned VM::src_pos_map on Minor GC
;;             (src/eval.cpp:3961, src/list.cpp, src/fluids.cpp:57, src/hashtab.cpp:254,277,
;;              src/struct.cpp:252, src/goops.cpp:85, src/properties.cpp:35,333)
;;
;; Commit 7cebfc9 removed `OldAllocScope` from `VM::call_subr`, so C++ primitives now
;; run with `alloc_gen_ == GEN_YOUNG`. Mutating an old-generation container (`PairObj`,
;; `DynamicStateObj`, `HashTableObj`, `StructObj`, `HookObj`, etc.) with a freshly
;; allocated young `PairObj` leaves an untracked `OLD -> YOUNG` edge, causing Minor GC
;; to recycle the live young `BumpBlock` and overwrite live data (Use-After-Free)!

(use-modules (oop goops))

(define old-pair (cons #f #f))
(define old-fluid (make-fluid))
(define old-ht (make-hash-table 31))
(define-class <old-box> () (slot #:init-value #f))
(define old-inst (make <old-box>))

(define (churn-dead n)
  (let lp ((i 0) (acc 0))
    (if (= i n)
        acc
        (let ((p (cons 'corrupted 999)))
          (lp (+ i 1) (+ acc (if (pair? p) 1 0)))))))

(define (plant-all)
  (churn-dead 6000)
  (set-car! old-pair (cons 'alive 1))
  (churn-dead 6000)
  (fluid-set! old-fluid (cons 'alive 2))
  (churn-dead 6000)
  (hashq-set! old-ht 'k (cons 'alive 3))
  (churn-dead 6000)
  (slot-set! old-inst 'slot (cons 'alive 4))
  (churn-dead 6000)
  #f)

(define (driver)
  (plant-all)
  ((lambda (a b c d e f g h) (+ a b c d e f g h)) 0 0 0 0 0 0 0 0)
  (churn-dead 400000))

;; Warm up bytecode/JIT, then run Major GC so all 4 containers live in GEN_OLD
(driver)
(driver)
(set-car! old-pair #f)
(fluid-set! old-fluid #f)
(hashq-set! old-ht 'k #f)
(slot-set! old-inst 'slot #f)
(gc)

;; Trigger Minor GC UAF in default mode
(driver)

;; Also check VM::src_pos_map stale pointer reuse after Minor GC when positions are enabled
(read-enable 'positions)
(define (check-stale-src-props)
  (let lp ((i 0))
    (if (< i 150000)
        (begin (read (open-input-string "(a b)")) (lp (+ i 1)))))
  (let find ((i 0))
    (if (= i 150000)
        '()
        (let ((p (cons 1 2)))
          (if (null? (source-properties p))
              (find (+ i 1))
              (source-properties p))))))
(define (run-src-check n)
  (if (> n 0) (run-src-check (- n 1)) (check-stale-src-props)))
(do ((k 0 (+ k 1))) ((= k 10)) (run-src-check 1))
(define stale-props (check-stale-src-props))

(write (list (car old-pair)
             (fluid-ref old-fluid)
             (hashq-ref old-ht 'k)
             (slot-ref old-inst 'slot)
             stale-props))
(newline)
