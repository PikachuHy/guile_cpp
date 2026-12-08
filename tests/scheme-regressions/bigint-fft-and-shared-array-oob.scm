;; Reproduces: Out-of-bounds SIGSEGV in BigInt FFTCache::plans & make-shared-array
;;             stride overflow, plus GC UAF on unrooted `zero_idx` in make-shared-array
;;             (src/bigint.cpp:1111, 1688; src/numbers.cpp:862; src/arrays.cpp:872-908)

;; 1. `#e1e1000000000` must raise `out-of-range` (or `numerical-overflow`), NOT SIGSEGV
;;    via out-of-bounds write past `FFTCache::plans[21]`!
(define huge-exp-err
  (catch #t
    (lambda ()
      (string->number "#e1e1000000000")
      'no-error)
    (lambda (k . a)
      (and (memq k '(out-of-range numerical-overflow misc-error)) 'caught-cleanly))))

;; 2. Signed 64-bit overflow `(span * delta)` in `make-shared-array` must raise
;;    `out-of-range`, NOT bypass bounds check and SIGSEGV on `array-ref`!
(define shared-ovf-err
  (catch #t
    (lambda ()
      (let ((s (make-shared-array #(a b c)
                                  (lambda (i) (list (* i 6148914691236517206)))
                                  4)))
        (array-ref s 1)))
    (lambda (k . a) k)))

;; 3. Unrooted `std::vector<SCM> zero_idx` in `make-shared-array` suffers GC UAF when
;;    lower bounds are BignumObjs (`>= 2^61`) and `mapfunc` triggers GC!
(define zero-idx-uaf-ok
  (let* ((L (ash 1 61))
         (s0 (number->string L))
         (s1 (number->string (+ L 1)))
         (seen '()))
    (make-shared-array #(a b)
      (lambda (i j)
        (set! seen (cons (number->string i) seen))
        (gc)
        (do ((k 0 (+ k 1))) ((= k 3000)) (+ (ash 1 62) k))
        '(0))
      (list L (+ L 1))
      (list L (+ L 1)))
    (let check ((p seen))
      (or (null? p)
          (and (or (string=? (car p) s0) (string=? (car p) s1))
               (check (cdr p)))))))

(write (list huge-exp-err shared-ovf-err zero-idx-uaf-ok))
(newline)
