;; Permanent regression test covering:
;; 1) SRFI-1 HOF desugaring & literal-lambda inlining:
;;    1-list & 2-list map/map-in-order/for-each, fold, every, any, filter, filter-map, find
;; 2) SRFI-1 2-arg & 3-arg assoc/member (fast C++ leaf + custom predicate + error checks)
;; 3) Escape-only call/cc + dynamic-wind lowering (normal, escape, nested, side-effects, rebind, multi-shot)

(use-modules (srfi srfi-1))

(define (check tag got exp)
  (if (not (equal? got exp))
      (error "FAIL" tag got exp)))

;; 1. HOF desugaring + mutated params + mutated outer locals + exact return values
(define (test-hofs xs ys)
  (let ((acc 0))
    (let* ((m1 (map (lambda (x) (set! x (+ x 1)) (* x 2)) xs))
           (m2 (map (lambda (x y) (+ (* x 10) y)) xs ys))
           (m2-short (map (lambda (x y) (+ x y)) '(1 2 3 4) '(10 20)))
           (flt (filter (lambda (x) (set! x (+ x 1)) (even? x)) '(1 2 3 4 5)))
           (fmp (filter-map (lambda (x) (and (odd? x) (* x x))) '(1 2 3 4 5)))
           (ev1 (every (lambda (x) (and (> x 0) (* x 10))) '(1 2 3)))
           (ev2 (every (lambda (x) (< x 3)) '(1 2 3 4)))
           (ev0 (every (lambda (x) #f) '()))
           (an1 (any (lambda (x) (and (> x 2) (* x 100))) '(1 2 3 4)))
           (an2 (any (lambda (x) (> x 10)) '(1 2 3)))
           (fnd1 (find (lambda (x) (set! x (* x 2)) (= x 6)) '(1 2 3 4)))
           (fnd2 (find (lambda (x) (= x 99)) '(1 2 3)))
           (fld (fold (lambda (x s) (set! s (+ s x)) (+ s 1)) 0 '(1 2 3 4))))
      (for-each (lambda (x y) (set! acc (+ acc (* x y)))) xs ys)
      (list m1 m2 m2-short flt fmp ev1 ev2 ev0 an1 an2 fnd1 fnd2 fld acc))))

(do ((i 0 (+ i 1))) ((= i 30))
  (check 'hofs
         (test-hofs '(1 2 3) '(10 20 30))
         '((4 6 8) (20 40 60) (11 22) (1 3 5) (1 9 25) 30 #f #t 300 #f 3 #f 14 140)))

;; Improper list fallback must still raise proper error (and not crash)
(check 'map2-improper
       (catch 'wrong-type-arg
              (lambda () (map (lambda (x y) (+ x y)) '(1 2 . 3) '(4 5 6)))
              (lambda _ 'caught))
       'caught)
(check 'fold-improper
       (catch 'wrong-type-arg
              (lambda () (fold (lambda (x s) (+ x s)) 0 '(1 . 2)))
              (lambda _ 'caught))
       'caught)
;; Early-hit any on improper list matches SRFI-1!
(check 'any-improper-hit (any (lambda (x) (and (= x 1) 'yes)) '(1 . 2)) 'yes)

;; 2. SRFI-1 2-arg & 3-arg assoc / member
(define (test-assoc-member)
  (let ((al '(("alpha" . 1) ("beta" . 2) (gamma . 3) ((1 2) . 4))))
    (check 'assoc-str (assoc (string-copy "beta") al) '("beta" . 2))
    (check 'assoc-sym (assoc 'gamma al) '(gamma . 3))
    (check 'assoc-pair (assoc (list 1 2) al) '((1 2) . 4))
    (check 'assoc-miss (assoc "delta" al) #f)
    (check 'assoc-3arg (assoc "BETA" al string-ci=?) '("beta" . 2))
    (check 'mem-str (member (string-copy "b") '("a" "b" "c")) '("b" "c"))
    (check 'mem-sym (member 'y '(x y z)) '(y z))
    (check 'mem-pair (member (list 3 4) '((1 2) (3 4) (5 6))) '((3 4) (5 6)))
    (check 'mem-3arg (member 5 '(1 2 3 4 5) (lambda (a b) (= a b))) '(5))))

(do ((i 0 (+ i 1))) ((= i 30)) (test-assoc-member))
(check 'assoc-bad-alist
       (catch 'wrong-type-arg (lambda () (assoc "x" '(not-a-pair))) (lambda _ 'caught))
       'caught)
(check 'assoc-improper
       (catch 'wrong-type-arg (lambda () (assoc "x" '(("a" . 1) . 2))) (lambda _ 'caught))
       'caught)
(check 'member-improper
       (catch 'wrong-type-arg (lambda () (member "x" '("a" . 2))) (lambda _ 'caught))
       'caught)

;; 3. Escape-only call/cc + dynamic-wind lowering + side-effects + multi-shot + rebind
(define (esc-loop n)
  (let loop ((i 0) (acc 0))
    (if (= i n)
        acc
        (loop (+ i 1)
              (+ acc
                 (call/cc
                  (lambda (k)
                    (dynamic-wind
                      (lambda () #f)
                      (lambda () (if (even? i) (k 2) 1))
                      (lambda () #f)))))))))

(check 'esc-loop (esc-loop 500) 750)

;; Side-effecting dynamic-wind MUST still run before & after on escape!
(define dw-log '())
(define (side-effect-dw flag)
  (call/cc
   (lambda (k)
     (dynamic-wind
       (lambda () (set! dw-log (cons 'in dw-log)))
       (lambda () (if flag (k 'escaped) 'normal))
       (lambda () (set! dw-log (cons 'out dw-log)))))))
(check 'se-dw1 (side-effect-dw #t) 'escaped)
(check 'se-dw2 (side-effect-dw #f) 'normal)
(check 'se-dw-log (reverse dw-log) '(in out in out))

;; Multi-shot re-entrant call/cc MUST remain 100% intact!
(define saved-k #f)
(define ms-count 0)
(let ((v (call/cc (lambda (k) (set! saved-k k) 0))))
  (set! ms-count (+ ms-count 1))
  (if (< v 3) (saved-k (+ v 1))))
(check 'multi-shot ms-count 4)

;; Rebinding dynamic-wind and fold at runtime MUST bypass fast paths cleanly!
(define rebind-hits 0)
(define orig-dw dynamic-wind)
(set! dynamic-wind (lambda (b t a) (set! rebind-hits (+ rebind-hits 1)) (orig-dw b t a)))
(check 'rebind-dw-res (esc-loop 4) 6)
(check 'rebind-dw-hits rebind-hits 4)
(set! dynamic-wind orig-dw)

(define orig-fold fold)
(set! fold (lambda (f init lst) (set! rebind-hits (+ rebind-hits 10)) (orig-fold f init lst)))
(define (call-rebound-fold xs) (fold (lambda (x s) (+ x s)) 0 xs))
(check 'rebind-fold-res (call-rebound-fold '(1 2 3)) 6)
(check 'rebind-fold-hits rebind-hits 14)
(set! fold orig-fold)

(display "OK\n")
