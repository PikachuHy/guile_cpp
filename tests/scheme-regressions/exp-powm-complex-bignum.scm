;; Review R58:
;; 1. modulo-expt modulo 2^k with huge exponents (O(1) even/zero early exit &
;;    Carmichael 2^(k-2) odd-base exponent reduction in powm_2exp)
;; 2. Complex integer-expt with huge bignum exponent decaying to 0
;; 3. Guile 1.8.8 (expt 0 1+1i) => +nan.0+nan.0i preserved

;; 1. modulo-expt modulo 2^k with 2-million-bit exponents (instant with O(1) reduction)
(let ((huge (expt 2 2000000)))
  (write (list
    (modulo-expt 2 huge 16)
    (modulo-expt 0 huge 64)
    (modulo-expt 6 huge 256)
    (modulo-expt 3 huge 65536)
    (modulo-expt 3 (+ huge 1) 65536)
    (modulo-expt -3 (+ huge 3) 256)
    (modulo-expt 5 (+ huge 5) (* 16 17))
    (modulo-expt 3 0 8)
    (modulo-expt 3 1 2)
    (modulo-expt 3 3 4)
    (modulo-expt 2 3 16)
    (modulo-expt 2 4 16))))
(newline)

;; 2. Complex integer-expt with huge bignum exponent & Guile 1.8.8 0^(1+1i)
(let ((z (expt 0 1+1i)))
  (write (list
    (= (integer-expt 0.5+0.5i (expt 2 2000)) 0.0)
    (= (integer-expt 1+1i (- (expt 2 2000))) 0.0)
    (= (integer-expt 0+2i (- (expt 2 2000))) 0.0)
    (= (integer-expt 0+0.5i (expt 2 2000)) 0.0)
    (nan? (real-part z))
    (nan? (imag-part z)))))
(newline)
