;; Regression for pre-existing ARM64 JIT fall-through stack alias bug:
;; Falling through into a join label (`is_jtarget[pc]`) cleared `alias[]`
;; without first materializing aliased operand stack slots, corrupting
;; `(if cond expr local-var)` and `DUP` chains inside JIT loops (first observed
;; in `oop/goops/dispatch.scm` `cache-methods`).

(define (fallthrough-if-local n)
  (do ((i n (- i 1))
       (acc '() (let ((keep (even? i)))
                  (if keep (cons i acc) acc))))
      ((< i 0) acc)))

(define (fallthrough-nested-dup n)
  (let loop ((i 0) (acc 0) (last #f))
    (if (= i n)
        (list acc last)
        (let* ((x (if (even? i) i acc))
               (y (or (and (= (modulo i 3) 0) x) last)))
          (loop (+ i 1) (+ acc x) y)))))

;; Warm up past JIT threshold so both loops compile to native ARM64
(define r1 #f)
(define r2 #f)
(do ((k 0 (+ k 1)))
    ((= k 40))
  (set! r1 (fallthrough-if-local 6))
  (set! r2 (fallthrough-nested-dup 12)))

(write (list r1 r2))
(newline)
