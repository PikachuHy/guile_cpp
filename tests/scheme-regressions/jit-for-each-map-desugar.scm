;; Regression test: core & SRFI-1 map/for-each/fold/every/any desugaring,
;; 2-list forms, lexical shadowing, dynamic rebinding, improper-list checks,
;; and call/cc inside desugared callbacks.
(use-modules (srfi srfi-1))

;; 1. Warm JIT 1-list & 2-list map / for-each / fold / every / any
(define (run-hof-suite xs ys)
  (let ((acc 0)
        (pairs '()))
    (for-each (lambda (x) (set! acc (+ acc x))) xs)
    (for-each (lambda (x y) (set! pairs (cons (+ x y) pairs))) xs ys)
    (let ((m1 (map (lambda (x) (* x 2)) xs))
          (m2 (map (lambda (x y) (+ (* x 10) y)) xs ys))
          (f1 (fold (lambda (x s) (+ s x)) 0 xs))
          (ev (every (lambda (x) (> x 0)) xs))
          (an (any (lambda (x) (and (= x 4) 'found-four)) xs)))
      (list acc (reverse pairs) m1 m2 f1 ev an))))

(let ((res #f))
  (do ((i 0 (+ i 1))) ((= i 80))
    (set! res (run-hof-suite '(1 2 3 4 5) '(10 20 30 40 50))))
  (write res) (newline))

;; 2. Lexical shadowing of map / for-each / cons / null? / pair? must NOT be hijacked
(define (shadow-test)
  (let ((map (lambda (f lst) (list 'shadowed-map (f (car lst)))))
        (for-each (lambda (f lst) (list 'shadowed-fe (length lst)))))
    (list (map (lambda (x) (+ x 1)) '(10 20))
          (for-each (lambda (x) x) '(1 2 3)))))

(let ((res #f))
  (do ((i 0 (+ i 1))) ((= i 80))
    (set! res (shadow-test)))
  (write res) (newline))

;; 3. Improper list validation on desugared map / for-each
(define (bad-map lst)
  (catch #t
    (lambda () (map (lambda (x) (+ x 1)) lst))
    (lambda (k . a) k)))

(define (bad-fe2 a b)
  (catch #t
    (lambda () (for-each (lambda (x y) (+ x y)) a b) 'ok)
    (lambda (k . a) k)))

(let ((r1 #f) (r2 #f))
  (do ((i 0 (+ i 1))) ((= i 80))
    (set! r1 (bad-map (cons 1 (cons 2 3))))
    (set! r2 (bad-fe2 '(1 2) (cons 10 20))))
  (write (list r1 r2)) (newline))

;; 4. call/cc re-entry inside desugared map callback
(define (map-callcc-test)
  (let ((saved #f)
        (n 0))
    (let ((res (map (lambda (x)
                      (if (and (= x 2) (not saved))
                          (call-with-current-continuation
                           (lambda (k) (set! saved k) 20))
                          (* x 10)))
                    '(1 2 3))))
      (set! n (+ n 1))
      (if (= n 1)
          (saved 200)
          res))))

(write (map-callcc-test)) (newline)

;; 5. Dynamic rebinding of core for-each
(define *rebound-hits* 0)
(define (uses-fe xs)
  (let ((s 0))
    (for-each (lambda (x) (set! s (+ s x))) xs)
    s))
(do ((i 0 (+ i 1))) ((= i 80))
  (uses-fe '(1 2 3)))
(let ((orig for-each))
  (set! for-each (lambda (f xs) (set! *rebound-hits* (+ *rebound-hits* 1)) (orig f xs)))
  (let ((v (uses-fe '(4 5 6))))
    (set! for-each orig)
    (write (list v *rebound-hits*)) (newline)))
