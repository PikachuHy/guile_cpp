;; Comprehensive Bignum & Rational Benchmark Suite for guile_cpp
(define (now-ms)
  (let ((t (gettimeofday)))
    (+ (* (car t) 1000.0) (/ (cdr t) 1000.0))))

(define (bench name thunk)
  (let* ((t0 (now-ms))
         (res (thunk))
         (t1 (now-ms))
         (dt (- t1 t0)))
    (display name)
    (display ": ")
    (display (/ (round (* dt 100.0)) 100.0))
    (display " ms")
    (display " [check=")
    (display res)
    (display "]\n")))

;; Fast doubling Fibonacci
(define (fib n)
  (define (aux k)
    (if (= k 0)
        (cons 0 1)
        (let* ((p (aux (ash k -1)))
               (a (car p))
               (b (cdr p))
               (c (* a (- (* 2 b) a)))
               (d (+ (* a a) (* b b))))
          (if (even? k)
              (cons c d)
              (cons d (+ c d))))))
  (car (aux n)))

;; Binary splitting product [lo, hi]
(define (prod-range lo hi)
  (cond ((> lo hi) 1)
        ((= lo hi) lo)
        ((= (+ lo 1) hi) (* lo hi))
        (else
         (let ((mid (ash (+ lo hi) -1)))
           (* (prod-range lo mid) (prod-range (+ mid 1) hi))))))

;; 1. Small/medium bignum arithmetic (128-256 bit, 100k ops)
(bench "1. small-bignum-arith (128-256b x100k)"
  (lambda ()
    (let ((base (expt 2 128)))
      (let loop ((i 0) (acc base))
        (if (= i 100000)
            (remainder acc 1000003)
            (let* ((x (+ acc i))
                   (y (- x 123456789))
                   (z (quotient (* y 3) 2)))
              (loop (+ i 1) (+ base (logand z (- base 1))))))))))

;; 2. Sequential factorial(10000) (mul_1 heavy)
(bench "2. fact-seq(10000)"
  (lambda ()
    (let loop ((i 2) (acc 1))
      (if (> i 10000)
          (integer-length acc)
          (loop (+ i 1) (* acc i))))))

;; 3. Binary-splitting factorial(50000) (balanced mul)
(bench "3. fact-tree(50000)"
  (lambda ()
    (integer-length (prod-range 1 50000))))

;; 4. Fibonacci fast doubling (69k, 347k, 1.38M bits)
(bench "4a. fib(100000)" (lambda () (integer-length (fib 100000))))
(bench "4b. fib(500000)" (lambda () (integer-length (fib 500000))))
(bench "4c. fib(2000000)" (lambda () (integer-length (fib 2000000))))

;; Precompute operands for mul/div/gcd/modexp/str/bitwise
(define a2048 (+ (expt 2 2047) (fib 2900)))
(define b2048 (+ (expt 2 2047) (fib 2899)))
(define a16k (+ (expt 2 16383) (fib 23000)))
(define b16k (+ (expt 2 16383) (fib 22999)))
(define a256k (+ (expt 2 262143) (fib 370000)))
(define b256k (+ (expt 2 262143) (fib 369999)))

;; 5. Direct mul benchmarks across sizes
(bench "5a. mul 2048b x 2048b (x10000)"
  (lambda ()
    (let loop ((i 0) (s 0))
      (if (= i 10000) (remainder s 1000003)
          (loop (+ i 1) (logxor s (* a2048 b2048)))))))

(bench "5b. mul 16384b x 16384b (x500)"
  (lambda ()
    (let loop ((i 0) (s 0))
      (if (= i 500) (remainder s 1000003)
          (loop (+ i 1) (logxor s (* a16k b16k)))))))

(bench "5c. mul 262144b x 262144b (x20)"
  (lambda ()
    (let loop ((i 0) (s 0))
      (if (= i 20) (remainder s 1000003)
          (loop (+ i 1) (logxor s (* a256k b256k)))))))

;; 6. Division benchmarks across sizes
(define d4096 (+ (* a2048 b2048) 1234567))
(define d32k (+ (* a16k b16k) 1234567))
(define d256k (+ (* a256k b256k) 1234567))

(bench "6a. div 2048b / fixnum (x50000)"
  (lambda ()
    (let loop ((i 0) (s 0))
      (if (= i 50000) s
          (loop (+ i 1) (+ s (remainder a2048 1000000007)))))))

(bench "6b. div 4096b / 2048b (x5000)"
  (lambda ()
    (let loop ((i 0) (s 0))
      (if (= i 5000) (remainder s 1000003)
          (loop (+ i 1) (logxor s (quotient d4096 b2048)))))))

(bench "6c. div 32768b / 16384b (x200)"
  (lambda ()
    (let loop ((i 0) (s 0))
      (if (= i 200) (remainder s 1000003)
          (loop (+ i 1) (logxor s (quotient d32k b16k)))))))

(bench "6d. div 524288b / 262144b (x10)"
  (lambda ()
    (let loop ((i 0) (s 0))
      (if (= i 10) (remainder s 1000003)
          (loop (+ i 1) (logxor s (quotient d256k b256k)))))))

;; 7. GCD benchmarks (worst-case consecutive Fibonacci)
(define gf1 (fib 1500))
(define gf2 (fib 1499))
(define gl1 (fib 45000))
(define gl2 (fib 44999))

(bench "7a. gcd 1024b fib-pair (x1000)"
  (lambda ()
    (let loop ((i 0) (s 0))
      (if (= i 1000) s
          (loop (+ i 1) (+ s (gcd gf1 gf2)))))))

(bench "7b. gcd 31000b fib-pair (x10)"
  (lambda ()
    (let loop ((i 0) (s 0))
      (if (= i 10) s
          (loop (+ i 1) (+ s (gcd gl1 gl2)))))))

;; 8. Modular exponentiation (RSA-2048)
(define rsa-mod (logior a2048 1)) ; odd 2048-bit modulus
(define rsa-exp (+ b2048 17))
(define rsa-base (+ (expt 3 500) 7))

(bench "8. modulo-expt 2048b (x20)"
  (lambda ()
    (let loop ((i 0) (s 0))
      (if (= i 20) (remainder s 1000003)
          (loop (+ i 1) (logxor s (modulo-expt (+ rsa-base i) rsa-exp rsa-mod)))))))

;; 9. Base conversion (dec & hex, 100k digits)
(define f500k (fib 500000))
(define f500k-dec #f)
(define f500k-hex #f)

(bench "9a. number->string dec (104k digits)"
  (lambda ()
    (set! f500k-dec (number->string f500k 10))
    (string-length f500k-dec)))

(bench "9b. string->number dec (104k digits)"
  (lambda ()
    (let ((v (string->number f500k-dec 10)))
      (if (= v f500k) 1 0))))

(bench "9c. number->string hex (86k digits)"
  (lambda ()
    (set! f500k-hex (number->string f500k 16))
    (string-length f500k-hex)))

(bench "9d. string->number hex (86k digits)"
  (lambda ()
    (let ((v (string->number f500k-hex 16)))
      (if (= v f500k) 1 0))))

;; 10. Bitwise ops (4096-bit signed & unsigned)
(define neg-d4096 (- d4096))
(bench "10. bitwise 4096b (x20000)"
  (lambda ()
    (let loop ((i 0) (s 0))
      (if (= i 20000) s
          (let* ((x (logand d4096 neg-d4096))
                 (y (logior x (ash a2048 17)))
                 (z (logxor y (ash b2048 -13))))
            (loop (+ i 1) (+ s (logcount z) (integer-length z))))))))

;; 11. Exact rational harmonic sum H(2000)
(bench "11. rational harmonic H(2000)"
  (lambda ()
    (let loop ((k 1) (acc 0))
      (if (> k 2000)
          (integer-length (numerator acc))
          (loop (+ k 1) (+ acc (/ 1 k)))))))
