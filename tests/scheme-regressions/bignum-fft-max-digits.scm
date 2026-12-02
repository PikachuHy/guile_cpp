;; Guard for the double-precision FFT error bound: operands whose balanced
;; 16-bit digits all have maximal magnitude, checked modulo independent
;; primes (reductions use 1-limb division, not FFT). Sizes span the FFT16,
;; FFT15, FFT14 and NTT ranges. Expected values verified with Python; GNU
;; 1.8.8 itself reports false mismatches here (fixnum multiply overflow).
(define primes '(2305843009213693951 1000000007 998244353))
(define (pattern bits word) (* word (quotient (- (ash 1 bits) 1) 65535)))
(define (mulmod a b p) (modulo (* a b) p))
(define (ok? a b)
  (let ((prod (* a b)))
    (let loop ((ps primes))
      (or (null? ps)
          (let ((p (car ps)))
            (and (= (modulo prod p) (mulmod (modulo a p) (modulo b p) p))
                 (loop (cdr ps))))))))
(define (bad-sizes w1 w2)
  (let loop ((sizes '(65536 262144 1048576 2097152 4194304 8388608)) (acc '()))
    (if (null? sizes) (reverse acc)
        (let ((a (pattern (car sizes) w1)) (b (pattern (car sizes) w2)))
          (loop (cdr sizes) (if (and (ok? a a) (ok? a b)) acc (cons (car sizes) acc)))))))
(write (list (bad-sizes 32768 32768) (bad-sizes 65535 32768)
             (bad-sizes 32767 32769) (bad-sizes 49151 16385)))
(newline)
