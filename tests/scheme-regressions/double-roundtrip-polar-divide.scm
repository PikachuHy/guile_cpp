;; Review R59:
;; 1. number->string / string->number exact IEEE-754 double round-trip
;;    (including DBL_MAX which %.15g rounded past DBL_MAX causing out-of-range!)
;; 2. make-rectangular / make-polar preserve exact real when imag/angle is exact 0
;; 3. divide reports subr "divide" (not "/") on type and zero-division errors

(define (try thunk)
  (catch #t
    (lambda () (list 'ok (thunk)))
    (lambda (k subr . rest) (list 'err k subr))))

(define (rt-ok? x)
  (let ((r (try (lambda () (string->number (number->string x))))))
    (and (eq? (car r) 'ok) (eqv? (cadr r) x))))

(define dbl-max (* (- 2.0 (expt 2.0 -52)) (expt 2.0 1023)))
(define dbl-eps-1 (+ 1.0 (expt 2.0 -52)))
(define pi (acos -1.0))

;; 1. IEEE-754 double round-trip (and clean short printing preserved for 0.1 / 0.5)
(write (list
  (rt-ok? dbl-max)
  (rt-ok? (- dbl-max))
  (rt-ok? dbl-eps-1)
  (rt-ok? pi)
  (rt-ok? (/ 1.0 3.0))
  (rt-ok? (expt 2.0 -1074))
  (string=? (number->string 0.1) "0.1")
  (string=? (number->string 0.5) "0.5")))
(newline)

;; 2. make-rectangular & make-polar with exact 0 imag / angle
(define big (expt 2 2000))
(write (list
  (let ((x (make-rectangular 3 0))) (and (exact? x) (= x 3)))
  (let ((x (make-rectangular 3/2 0))) (and (exact? x) (= x 3/2)))
  (let ((x (make-rectangular big 0))) (and (exact? x) (= x big)))
  (let ((x (make-rectangular 3 0.0))) (and (inexact? x) (= x 3.0)))
  (let ((x (make-polar 3 0))) (and (exact? x) (= x 3)))
  (let ((x (make-polar big 0))) (and (exact? x) (= x big)))
  (let ((x (make-polar 0 1))) (and (exact? x) (= x 0)))))
(newline)

;; 3. divide error subr name
(write (list
  (try (lambda () (divide "bad" 1)))
  (try (lambda () (divide 1 "bad")))
  (try (lambda () (divide 1 0)))))
(newline)
