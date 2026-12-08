;; R53: numbers.cpp bitwise/arith arg positions, subr names, bit-extract split irritants & rooting

(define (catch-err thunk)
  (catch #t
    (lambda () (list 'ok (thunk) #f #f))
    (lambda (key . args)
      (list 'err key
            (and (pair? args) (car args))
            (and (pair? args) (pair? (cdr args)) (pair? (cddr args)) (caddr args))
            (and (pair? args) (pair? (cdr args)) (pair? (cddr args)) (pair? (cdddr args)) (cadddr args))))))

(define (err-sig thunk)
  (let ((r (catch-err thunk)))
    (list (car r) (cadr r) (caddr r)
          (and (pair? (cadddr r)) (car (cadddr r))))))

;; 1. Unary - / /, logand / logior / logxor, and variadic +/-/*///gcd/lcm/log* exact arg pos
(write
 (list 'unary-variadic-pos
       (err-sig (lambda () (- 'bad)))
       (err-sig (lambda () (/ 'bad)))
       (err-sig (lambda () (logand 'bad)))
       (err-sig (lambda () (logior 'bad)))
       (err-sig (lambda () (logxor 'bad)))
       (err-sig (lambda () (+ 1 2 'bad)))
       (err-sig (lambda () (- 1 2 'bad)))
       (err-sig (lambda () (* 1 2 'bad)))
       (err-sig (lambda () (/ 1 2 'bad)))
       (err-sig (lambda () (gcd 'bad 2 3)))
       (err-sig (lambda () (gcd 2 3 'bad)))
       (err-sig (lambda () (lcm 'bad 2 3)))
       (err-sig (lambda () (lcm 2 3 'bad)))
       (err-sig (lambda () (logand 'bad 2 3)))
       (err-sig (lambda () (logand 2 3 'bad)))
       (err-sig (lambda () (logior 'bad 2 3)))
       (err-sig (lambda () (logxor 2 3 'bad)))))
(newline)

;; 2. logtest subr name, ash arg order, bit-extract arg order & split start/end irritants
(write
 (list 'bitwise-contracts
       (err-sig (lambda () (logtest 'bad 1)))
       (err-sig (lambda () (logtest 1 'bad)))
       (err-sig (lambda () (ash 'bad 'bad2)))
       (err-sig (lambda () (bit-extract 'bad 'bad2 'bad3)))
       (let ((r (catch-err (lambda () (bit-extract #xff 4 2)))))
         (list (car r) (cadr r) (caddr r) (car (cddddr r))))
       (let ((r (catch-err (lambda () (bit-extract #xff -1 2)))))
         (list (car r) (cadr r) (caddr r) (car (cddddr r))))))
(newline)

;; 3. Variadic bignum gcd/logand/logior/logxor/+/* GC rooting sanity
(let ((b1 (expt 2 100))
      (b2 (+ (expt 2 100) 12))
      (b3 (+ (expt 2 100) 24)))
  (write (list 'var-bignum
               (gcd b1 b2 b3)
               (logand b1 b2 b3)
               (= (+ b1 b2 b3) (+ (* 3 b1) 36))))
  (newline))
