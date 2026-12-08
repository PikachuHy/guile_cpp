;; Review R96: JIT `OP_MAKE_CLOSURE` allocates CompactClosures with `OBJ_FLAG_JIT_FAST`
;; directly into `Heap::cur_block_` without setting `cur_block_->has_jit_fast = 1`.
;; When a subsequent fast slow-op inside the SAME `jit_invoke` (`SLOW_CALL_SUBR`,
;; `SLOW_HASH*_SET`, `SLOW_REVERSE`, `SLOW_MAKE_CLOSURE`, or `jit_resolve_indirect_c`)
;; flushes `cur_block_` via allocation/GC before `jit_invoke` returns to
;; `mark_cur_block_jit_fast()`, the block moves to `young_blocks_`/`old_blocks_` with
;; `has_jit_fast == 0`. After cluster invalidation + `(gc)`, `gc.cpp` skips detaching
;; the zombie `gc_next` pointer, so newly compiled JIT clusters overwrite the freed code
;; memory and invoking the live CompactClosure jumps into arbitrary overwritten code!

(define (r96-helper x) (+ x 100))
(define (id-fn x) x)
(let lp ((i 0))
  (if (< i 300)
      (begin (r96-helper i) (id-fn i) (lp (+ i 1)))))

(define *kept* (make-vector 64 #f))

;; Populate `free_blocks_` with clean `has_jit_fast == 0` blocks
(let ((tmp (make-list 300000 0))) (length tmp))
(gc)

(define (make-and-promote)
  (let lp ((i 0))
    (if (< i 16)
        (let ((c (lambda (x) (+ i (r96-helper x)))))
          (vector-set! *kept* i c)
          (let ((lst (make-list 10000 i)))
            (if (pair? lst) (lp (+ i 1)) 0)))
        0)))

(define (invoke-cb fn x) (fn x))
(define (scrub n) (if (= n 0) 0 (+ 1 (scrub (- n 1)))))

;; Warm up `invoke-cb` (with already-JITted `id-fn`) and `make-and-promote`
(let lp ((i 0))
  (if (< i 300)
      (begin (invoke-cb id-fn i) (lp (+ i 1)))))
(let lp ((i 0))
  (if (< i 10)
      (begin (make-and-promote) (lp (+ i 1)))))

(make-and-promote)

;; Invalidate `make-and-promote`'s cluster (becomes zombie), scrub C stack, and sweep zombies
(set! r96-helper (lambda (x) (+ x 200)))
(scrub 200)
(gc)
(scrub 200)
(gc)

;; Compile tiny unrelated lambdas to overwrite ALL freed slots in JitCodePool (including tail fragments!)
(let lp ((k 0))
  (if (< k 80)
      (let ((f (eval `(lambda (x) (+ x ,(+ 90000 k))) (current-module))))
        (let w ((j 0))
          (if (< j 300) (begin (f j) (w (+ j 1)))))
        (lp (+ k 1)))))

;; Invoke the live CompactClosures via JIT indirect call fast path
(write (list (invoke-cb (vector-ref *kept* 0) 5)
             (invoke-cb (vector-ref *kept* 5) 5)
             (invoke-cb (vector-ref *kept* 15) 5)))
(newline)
