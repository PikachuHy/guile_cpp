;; Regression: BigInt to_string_dc double zero-padding, mpn_mul_fft cyclic wraparound,
;; BigInt::pow_ui overflow & LimbPool uint32 truncation, ash INT64_MIN, bit-extract huge end.
(define (err-key thunk) (catch #t thunk (lambda (k . a) k)))

;; 1. to_string_dc double zero-padding (>32 limbs)
(define r-str
  (let* ((n (+ (expt 10 700) 42))
         (s (number->string n)))
    (list (string-length s) (= (string->number s) n))))

;; 2. mpn_mul_fft cyclic wraparound for bits==15 (N=262144, bits_a=1966080)
(define r-fft
  (let* ((a (- (ash 1 1966080) 1))
         (sq (* a a)))
    (list (odd? a) (odd? sq) (modulo sq 16))))

;; 3. BigInt::pow_ui overflow & LimbPool 32-bit truncation must throw catchable error
(define r-ovf
  (list (symbol? (err-key (lambda () (integer-expt 65536 (ash 1 60)))))
        (symbol? (err-key (lambda () (integer-expt 2 (ash 1 38)))))))

;; 4. ash INT64_MIN & bit-extract huge end
(define r-bit
  (list (ash (expt 2 100) (- (expt 2 63)))
        (bit-extract 5 0 (expt 2 40))))

(write (list r-str r-fft r-ovf r-bit))
(newline)
