;; Round 9 review regressions:
;; 1. string->number exactness on zero-imag complex (#e0.1+0i, #e+inf.0+0i, #e1e400+0i, 3+0i, #e0.1@0)
;; 2. double_to_string_radix normalized scientific notation for non-power-of-two radices
;; 3. rationalize with +nan.0 tolerance on exact integers
;; 4. 1-arg lcm on integer-valued inexact reals (matching 1-arg gcd / Guile 1.8.8)
;; 5. GC rooting across bignum fraction / rationalize / integer-expt allocations
;; 6. VM & JIT hash-ref/hash-set!/hashv-ref/hashv-set! honoring GOOPS equal?/eqv? on symbol/string/fixnum keys

(use-modules (oop goops))

;; 1. string->number exactness & #e complex
(define (try-s2n s)
  (catch #t (lambda () (string->number s)) (lambda (k . a) k)))

(define s2n-results
  (list
   (equal? (try-s2n "#e0.1+0i") 1/10)
   (equal? (try-s2n "#e0.1@0") 1/10)
   (eq? (try-s2n "#e+inf.0+0i") 'out-of-range)
   (eq? (try-s2n "#e+inf.0@0") 'out-of-range)
   (equal? (try-s2n "#e1e400+0i") (expt 10 400))
   (let ((x (try-s2n "3+0i"))) (and (inexact? x) (= x 3)))
   (let ((x (try-s2n "3/2+0i"))) (and (inexact? x) (= x 3/2)))
   (let ((x (try-s2n "3+0.0i"))) (and (inexact? x) (= x 3)))
   (let ((x (try-s2n "3.0+0i"))) (and (inexact? x) (= x 3)))
   (let ((x (try-s2n "#e3+0.0i"))) (and (exact? x) (= x 3)))
   (try-s2n "#e1+2i")))

;; 2. double_to_string_radix normalized scientific notation (1 <= leading digit < radix, dot at index 1)
(define (sci-normalized? s)
  (and (>= (string-length s) 4)
       (not (char=? (string-ref s 0) #\0))
       (char=? (string-ref s 1) #\.)))

(define radix-results
  (list
   (sci-normalized? (number->string (expt 3.0 -4) 3))
   (sci-normalized? (number->string (expt 3.0 -5) 3))
   (sci-normalized? (number->string (expt 3.0 -20) 3))
   (sci-normalized? (number->string (expt 3.0 50) 3))
   (sci-normalized? (number->string (expt 5.0 -5) 5))
   (sci-normalized? (number->string (expt 7.0 -10) 7))))

;; 3. rationalize with +nan.0 tolerance
(define rat-results
  (list
   (nan? (rationalize 5 +nan.0))
   (let ((x (rationalize 5 +inf.0))) (and (exact? x) (= x 5)))))

;; 4. 1-arg lcm domain & inexactness
(define (try-lcm x)
  (catch #t (lambda () (lcm x)) (lambda (k . a) k)))

(define lcm-results
  (list
   (eq? (try-lcm -6.0) 'wrong-type-arg)
   (eq? (try-lcm 6.0) 'wrong-type-arg)
   (equal? (try-lcm -6) 6)
   (try-lcm 1/2)
   (try-lcm 1.5)
   (try-lcm +inf.0)))

;; 5. GC rooting stress on fractions / rationalize / integer-expt
(define gc-num-ok
  (let loop ((i 0) (ok #t))
    (if (= i 15)
        ok
        (let* ((a (+ (ash 1 70) (* i 2) 1))
               (b (+ (ash 1 70) (* i 2) 3))
               (q (/ a b))
               (s (+ (/ 1 (ash 1 70)) (/ 1 (ash 1 71))))
               (p (expt (/ 3 5) (+ 80 i)))
               (m (/ most-negative-fixnum -3))
               (r (rationalize q (/ 1 (ash 1 150))))
               (step-ok (and (equal? s (/ 3 (ash 1 71)))
                             (equal? (* p (expt 5 (+ 80 i))) (expt 3 (+ 80 i)))
                             (equal? (* m -3) most-negative-fixnum)
                             (<= (abs (- r q)) (/ 1 (ash 1 150))))))
          (loop (+ i 1) (and ok step-ok))))))

;; 6. VM & JIT hash-ref / hash-set! / hashv-ref / hashv-set! with GOOPS equal? / eqv?
(define-class <sym-box> () (k #:init-keyword #:k #:accessor sb-k))
(define-method (equal? (a <symbol>) (b <sym-box>)) (eq? a (sb-k b)))
(define-method (equal? (a <sym-box>) (b <symbol>)) (eq? (sb-k a) b))
(define-method (equal? (a <string>) (b <sym-box>)) (and (string? (sb-k b)) (string=? a (sb-k b))))
(define-method (equal? (a <sym-box>) (b <string>)) (and (string? (sb-k a)) (string=? (sb-k a) b)))
(define-method (equal? (a <sym-box>) (b <sym-box>)) (equal? (sb-k a) (sb-k b)))

(define-class <num-box> () (n #:init-keyword #:n #:accessor nb-n))
(define-method (eqv? (a <integer>) (b <num-box>)) (= a (nb-n b)))
(define-method (eqv? (a <num-box>) (b <integer>)) (= (nb-n a) b))
(define-method (eqv? (a <num-box>) (b <num-box>)) (= (nb-n a) (nb-n b)))

(define ht-eq (make-hash-table 31))
(define sb1 (make <sym-box> #:k (quote init)))
(hash-set! ht-eq sb1 (quote orig-sym))

(define match-sym
  (let loop ((i 0))
    (if (= i 400) #f
        (let ((s (string->symbol (string-append "gsym-" (number->string i)))))
          (slot-set! sb1 (quote k) s)
          (if (eq? (hash-ref ht-eq s) (quote orig-sym)) s (loop (+ i 1)))))))

(define (hot-hash-ref tbl k)
  (let loop ((i 0) (res #f))
    (if (= i 350) res (loop (+ i 1) (hash-ref tbl k)))))

(define (hot-hash-set tbl k v)
  (let loop ((i 0) (res #f))
    (if (= i 350) res (loop (+ i 1) (hash-set! tbl k v)))))

(define sym-hit-1 (and match-sym (hot-hash-ref ht-eq match-sym)))
(if match-sym (hot-hash-set ht-eq match-sym (quote updated-sym)))
(define sym-hit-2 (and match-sym (hash-ref ht-eq sb1)))

;; String key matching <sym-box> in hash-ref
(define ht-str (make-hash-table 31))
(define sb2 (make <sym-box> #:k "init"))
(hash-set! ht-str sb2 (quote orig-str))

(define match-str
  (let loop ((i 0))
    (if (= i 400) #f
        (let ((s (string-append "gstr-" (number->string i))))
          (slot-set! sb2 (quote k) s)
          (if (eq? (hash-ref ht-str s) (quote orig-str)) s (loop (+ i 1)))))))

(define str-hit-1 (and match-str (hot-hash-ref ht-str match-str)))
(if match-str (hot-hash-set ht-str match-str (quote updated-str)))
(define str-hit-2 (and match-str (hash-ref ht-str sb2)))

;; Fixnum key matching <num-box> in hashv-ref / hashv-set!
(define ht-v (make-hash-table 31))
(define nb1 (make <num-box> #:n -1))
(hashv-set! ht-v nb1 (quote orig-num))

(define match-num
  (let loop ((i 0))
    (if (= i 400) #f
        (begin
          (slot-set! nb1 (quote n) i)
          (if (eq? (hashv-ref ht-v i) (quote orig-num)) i (loop (+ i 1)))))))

(define (hot-hashv-ref tbl k)
  (let loop ((i 0) (res #f))
    (if (= i 350) res (loop (+ i 1) (hashv-ref tbl k)))))

(define (hot-hashv-set tbl k v)
  (let loop ((i 0) (res #f))
    (if (= i 350) res (loop (+ i 1) (hashv-set! tbl k v)))))

(define num-hit-1 (and match-num (hot-hashv-ref ht-v match-num)))
(if match-num (hot-hashv-set ht-v match-num (quote updated-num)))
(define num-hit-2 (and match-num (hashv-ref ht-v nb1)))

(write
 (list s2n-results
       radix-results
       rat-results
       lcm-results
       gc-num-ok
       (list sym-hit-1 sym-hit-2 str-hit-1 str-hit-2 num-hit-1 num-hit-2)))
(newline)
