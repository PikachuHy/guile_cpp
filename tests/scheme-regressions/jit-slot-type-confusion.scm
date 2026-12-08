;; Review R97: JIT `slot_type` propagation forgot to call `invalidate_slot_type`
;; on `OP_MAKE_VEC`, slow-path `OP_MAKE_CLOSURE` (e.g. rest-arg lambda), slow-path
;; `OP_HASH*_REF`/`SET`, spilled `OP_ASSQ`/`OP_MEMQ`, `OP_UPVAL_BOX_REF` self-hint,
;; and popped slots after `OP_POP` / `Peephole 2/2b/2c`.
;; As a result, a non-fixnum/non-pair value (VectorObj*, PairObj*, ClosureObj*)
;; inherits `SlotType::Fixnum` or `SlotType::Pair`, skipping runtime tag checks in
;; `OP_ADD2` / `OP_LT2` / `OP_CAR` and producing corrupt pointers (`#<unknown>`) or
;; reading arbitrary memory!

(define (try-err thunk)
  (catch #t
    (lambda () (thunk))
    (lambda (k . a) k)))

;; Case 1: OP_MAKE_VEC inherits SlotType::Fixnum from argument 1 (`2`)
(define (r97-make-vec-lt trigger?)
  (if trigger?
      (if (< (make-vector 2 0) 10) 'bogus-lt 'bogus-ge)
      0))

(define (r97-make-vec-add trigger?)
  (if trigger?
      (+ (make-vector 2 0) 1)
      0))

;; Case 2: Slow-path OP_MAKE_CLOSURE (rest-arg lambda -> SLOW_MAKE_CLOSURE)
;; pushed onto a stack slot that previously held SlotType::Pair (from `pair?`)
;; or SlotType::Fixnum (from `<`), then passed to `car` or `+`!
(define (r97-make-closure-after-pair p trigger?)
  (if trigger?
      (if (pair? p)
          (car (lambda (a . r) a))
          'not-pair)
      0))

;; Case 3: Spilled OP_ASSQ (more than 7 live slots -> `avs` spilled)
;; inherits SlotType::Fixnum from key `1`, then adds 1 to the returned pair!
(define (r97-spilled-assq al a b c d e f g trigger?)
  (if trigger?
      (let ((r (+ (assq 1 al) 1)))
        (+ a b c d e f g r))
      (+ a b c d e f g)))

;; Warm up all functions into ARM64 JIT!
(define sample-al '((1 . val)))
(let lp ((i 0))
  (if (< i 200)
      (begin
        (r97-make-vec-lt #f)
        (r97-make-vec-add #f)
        (r97-make-closure-after-pair '(1 . 2) #f)
        (r97-spilled-assq sample-al 1 2 3 4 5 6 7 #f)
        (lp (+ i 1)))))

(define r1 (try-err (lambda () (r97-make-vec-lt #t))))
(define r2 (try-err (lambda () (r97-make-vec-add #t))))
(define r3 (try-err (lambda () (r97-make-closure-after-pair '(1 . 2) #t))))
(define r4 (try-err (lambda () (r97-spilled-assq sample-al 1 2 3 4 5 6 7 #t))))

(write (list r1 r2 r3 r4))
(newline)
