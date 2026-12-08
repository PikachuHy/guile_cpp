;; Reproduces: Generational GC nursery tenuring storm via OldAllocScope on
;;             ordinary C++ primitives (include/guile_cpp/vm.hpp:759-768,
;;             src/eval.cpp:3533-3538, src/vm.cpp:351-362)
;;
;; Only 22 primitives in `kNoTenureSubrs` (e.g. `string?`) keep `GEN_YOUNG` active.
;; Calling ANY other pure C++ primitive (such as `eof-object?`, a 1-instruction
;; immediate tag check) enters `OldAllocScope`, invoking `tenure_young_blocks()`
;; on every call. Short-lived pairs get prematurely promoted to `GEN_OLD` instead
;; of dying in O(1) Minor GC, inflating GC pause time by >100x!

(define (gc-time-val)
  (cdr (assq 'gc-time-taken (gc-stats))))

(define (run-with-string-pred n)
  (let lp ((i 0) (cnt 0))
    (if (= i n)
        cnt
        (let ((p (cons i i)))
          (lp (+ i 1) (if (string? p) (+ cnt 1) cnt))))))

(define (run-with-eof-pred n)
  (let lp ((i 0) (cnt 0))
    (if (= i n)
        cnt
        (let ((p (cons i i)))
          (lp (+ i 1) (if (eof-object? p) (+ cnt 1) cnt))))))

;; Warm up both functions
(run-with-string-pred 100)
(run-with-eof-pred 100)

(gc)
(define g0 (gc-time-val))
(run-with-string-pred 4000000)
(define gc-notenure (max 1 (- (gc-time-val) g0)))

(gc)
(define g1 (gc-time-val))
(run-with-eof-pred 4000000)
(define gc-tenure (- (gc-time-val) g1))

;; Expected: replacing `string?` with `eof-object?` should not blow up GC time by >10x.
;; Actual on guile_cpp: ~100us vs ~20,000us (~150x-200x GC pause-time explosion).
(write (<= gc-tenure (* 10 (max 200 gc-notenure))))
(newline)
