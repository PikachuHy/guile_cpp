;; Campaign 3 Wave 6 (R101-R120): Numeric Tower, Complex, Parsing, Locale & BigInt Regressions

(define (assert-true name cond)
  (if (not cond)
      (error (string-append "FAIL " name))))

(define (assert-eqv name got expected)
  (if (not (equal? got expected))
      (error (string-append "FAIL " name) got expected)))

(define (approx=? a b tol)
  (<= (magnitude (- a b)) tol))

;; 1. R102-1 & R102-2: Scaled complex division (no overflow/underflow/FMA noise)
(assert-eqv "cdiv-huge-self" (/ 1e308+1e308i 1e308+1e308i) 1.0)
(assert-eqv "cdiv-huge-conj" (/ 1e308+1e308i 1e308-1e308i) 0.0+1.0i)
(assert-eqv "cdiv-200-self"  (/ 1e200+1e200i 1e200+1e200i) 1.0)
(assert-eqv "cdiv-m200-self" (/ 1e-200+1e-200i 1e-200+1e-200i) 1.0)
(assert-true "rdiv-tiny-1" (approx=? (/ 1e-300 1e-200+1e-300i) 1e-100-1e-200i 1e-114))
(assert-true "rdiv-tiny-2" (approx=? (/ 1e-300 1e-300+1e-200i) 1e-200-1e-100i 1e-114))
(let ((z1 (/ 1e308 1e200+1e-200i))
      (z2 (/ 1e308 1e-200+1e200i)))
  (assert-true "rdiv-ext-1-re" (approx=? (real-part z1) 1e108 1e94))
  (assert-true "rdiv-ext-1-im" (approx=? (imag-part z1) -1e-292 1e-306))
  (assert-true "rdiv-ext-2-re" (approx=? (real-part z2) 1e-292 1e-306))
  (assert-true "rdiv-ext-2-im" (approx=? (imag-part z2) -1e108 1e94)))
(let ((zinf (/ +inf.0 1e308+1e-308i)))
  (assert-true "rdiv-inf-re" (and (inf? (real-part zinf)) (> (real-part zinf) 0)))
  (assert-true "rdiv-inf-im" (and (inf? (imag-part zinf)) (< (imag-part zinf) 0))))

;; 2. R103-1: rational? / integer? tower parity on ±inf.0
(assert-eqv "rational-inf" (list (rational? +inf.0) (rational? -inf.0) (integer? +inf.0)) '(#t #t #t))

;; 3. R105-1 & R105-2: logbit? and bit-extract with unsigned 64-bit indices [2^63, 2^64-1]
(assert-eqv "logbit-u64-1" (logbit? (ash 1 63) -1) #t)
(assert-eqv "logbit-u64-2" (logbit? (ash 1 63) 1) #f)
(assert-eqv "logbit-u64-3" (logbit? (- (ash 1 64) 1) -1) #t)
(assert-eqv "bit-extract-u64-1" (bit-extract -1 (ash 1 63) (+ (ash 1 63) 4)) 15)
(assert-eqv "bit-extract-u64-2" (bit-extract 1 (ash 1 63) (+ (ash 1 63) 4)) 0)
(assert-eqv "bit-extract-u64-3" (bit-extract -1 (- (ash 1 64) 5) (- (ash 1 64) 1)) 15)

;; 4. R106-1, R106-2, R106-3, R107-1, R107-2: Transcendentals & scaling
(assert-true "pow-neg-huge" (approx=? ($expt (- (expt 2 1050)) -1.0) (- ($expt (expt 2 1050) -1.0)) 1e-322))
(let ((z1 (integer-expt 0+nan.0i 2))
      (z2 (integer-expt 0+inf.0i 2))
      (z3 (integer-expt (make-rectangular -0.0 1.0) 1)))
  (assert-true "iexpt-nan2" (and (nan? (real-part z1)) (nan? (imag-part z1))))
  (assert-true "iexpt-inf2" (and (inf? (real-part z2)) (< (real-part z2) 0) (nan? (imag-part z2))))
  (assert-eqv "iexpt-neg0-1" (number->string z3) "-0.0+1.0i"))
(assert-true "sqrt-tiny-neg" (nan? ($sqrt (- (/ 1 (expt 2 2000))))))
(assert-true "log-tiny-neg" (nan? ($log (- (/ 1 (expt 2 2000))))))
(assert-true "log10-tiny-neg" (nan? ($log10 (- (/ 1 (expt 2 2000))))))
(let ((l1 (log 1.5e308+1.5e308i))
      (l10 (log10 1.5e308+1.5e308i)))
  (assert-true "clog-large-re" (and (finite? (real-part l1)) (approx=? (real-part l1) 709.9482473405542 1e-9)))
  (assert-true "clog10-large-re" (and (finite? (real-part l10)) (approx=? (real-part l10) 308.32660625688766 1e-9))))

;; 5. R108-1 & R108-2: make-polar & angle error type
(assert-eqv "make-polar-0-inexact" (list (exact? (make-polar 0 0.0)) (exact? (make-polar 0 1.0))) '(#f #f))
(assert-eqv "make-polar-0-exact"   (list (exact? (make-polar 0 0)) (exact? (make-polar 0 1))) '(#t #t))
(assert-eqv "angle-err-type"
            (catch 'wrong-type-arg (lambda () (angle 'bad))
                   (lambda (k subr fmt args . rest) (cadr args)))
            "number")

;; 6. R109-1 & R110-1: Locale-independent string->number / number->string / read under comma-decimal LC_NUMERIC
(let ((old-loc (setlocale LC_NUMERIC)))
  (dynamic-wind
    (lambda () #f)
    (lambda ()
      (let ((ok (catch #t (lambda () (setlocale LC_NUMERIC "de_DE.UTF-8") #t) (lambda args #f))))
        (if ok
            (begin
              (assert-eqv "locale-str2num" (string->number "1.5") 1.5)
              (assert-eqv "locale-read" (call-with-input-string "1.5" read) 1.5)
              (assert-eqv "locale-num2str" (number->string 1.5) "1.5")
              (assert-eqv "locale-num2str-cpx" (number->string 1.5+2.5i) "1.5+2.5i")))))
    (lambda ()
      (setlocale LC_NUMERIC old-loc))))

;; 7. R109-2, R109-3, R110-2: Deferred #e non-finite parse, 0@huge polar, non-10 radix trailing zeros
(assert-eqv "e-inf-bad-polar" (string->number "#e+inf.0@abc") #f)
(assert-eqv "e-inf-bad-rect"  (string->number "#e+inf.0+abci") #f)
(assert-eqv "e-inf-rect-0i"
            (catch 'out-of-range (lambda () (string->number "#e+inf.0+0i")) (lambda args 'ok))
            'ok)
(assert-eqv "e-inf-polar-0"
            (catch 'out-of-range (lambda () (string->number "#e+inf.0@0")) (lambda args 'ok))
            'ok)
(assert-eqv "polar-0-huge"
            (string->number (string-append "0@" (number->string (expt 10 310))))
            0.0)
(let ((s3 (number->string (expt 3.0 -3) 3)))
  (assert-true "radix3-no-trailing-0" (not (char=? (string-ref s3 (- (string-length s3) 1)) #\0))))

;; 8. R115-1: BigInt MAX_LIMBS overflow via bytecode L_MUL2 & JIT must be catchable in Scheme (no SIGABRT!)
(define (trigger-mul-overflow)
  (let loop ((i 0) (x 1))
    (if (= i 43) (* x x) (loop (+ i 1) (ash x 100000000)))))

(assert-eqv "bigint-mul-overflow-catchable"
            (catch 'numerical-overflow
                   (lambda () (trigger-mul-overflow))
                   (lambda args 'caught))
            'caught)

(display "PASS\n")
