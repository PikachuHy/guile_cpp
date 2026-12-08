;; Regression: Comprehensive SRFI-1 multi-list (1/2/3/4-list) higher-order
;; procedures across both C++-hosted (src/srfi1_60.cpp) and Scheme-hosted
;; (share/guile/1.8/srfi/srfi-1.scm) implementations.
;; Covers %make-cyc-flags / %brent-update-cycs / %srfi1-make-cyc-flags /
;; %srfi1-brent-update-cycs on finite, unequal-length, mixed cyclic+finite,
;; and all-cyclic inputs.

(use-modules (srfi srfi-1))

(define (catch-key thunk)
  (catch #t
    (lambda () (list 'ok (thunk)))
    (lambda (k . args) k)))

(define cyc1 (circular-list 10 20))
(define cyc2 (circular-list 100 200 300))
(define cyc3 (circular-list 1 2))

;; 1. map / map-in-order / for-each (3-list & 4-list, unequal, mixed cyclic, all-cyclic)
(define r-map3 (map + '(1 2 3) '(10 20 30 40) '(100 200 300)))
(define r-map4 (map + '(1 2) '(10 20 30) '(100 200) '(1000 2000 3000)))
(define r-map-order
  (let ((log '()))
    (let ((out (map-in-order (lambda (a b c)
                               (set! log (cons a log))
                               (+ a b c))
                             '(1 2 3) '(10 20 30) '(100 200 300))))
      (list out (reverse log)))))
(define r-foreach3
  (let ((acc '()))
    (for-each (lambda (a b c) (set! acc (cons (+ a b c) acc)))
              '(1 2 3 4) '(10 20 30) '(100 200 300 400))
    (reverse acc)))
(define r-map-mixed (map + cyc1 cyc2 '(1 2 3 4)))
(define r-fe-mixed
  (let ((acc '()))
    (for-each (lambda (a b c) (set! acc (cons (+ a b c) acc)))
              cyc1 cyc2 '(1 2 3))
    (reverse acc)))
(define r-map-all-cyc (catch-key (lambda () (map + cyc1 cyc2 cyc3))))
(define r-fe-all-cyc (catch-key (lambda () (for-each (lambda (a b c) (+ a b c)) cyc1 cyc2 cyc3))))

;; 2. fold / fold-right (3-list, mixed cyclic, all-cyclic)
(define r-fold3 (fold (lambda (a b c acc) (+ a b c acc)) 0 '(1 2 3) '(10 20 30) '(100 200 300 400)))
(define r-fold-mixed (fold (lambda (a b c acc) (cons (+ a b c) acc)) '() cyc1 cyc2 '(1 2 3)))
(define r-fold-all-cyc (catch-key (lambda () (fold (lambda (a b c acc) acc) 0 cyc1 cyc2 cyc3))))
(define r-foldr3 (fold-right (lambda (a b c acc) (cons (+ a b c) acc)) '() '(1 2 3) '(10 20 30) '(100 200 300)))

;; 3. filter-map / append-map / append-map! / map! / pair-for-each (3-list)
(define r-fmap3 (filter-map (lambda (a b c) (and (even? (+ a b c)) (+ a b c)))
                            '(1 2 3 4) '(10 20 30 40) '(101 200 301 400)))
(define r-fmap-mixed (filter-map (lambda (a b c) (and (odd? c) (+ a b c))) cyc1 cyc2 '(1 2 3 4)))
(define r-fmap-all-cyc (catch-key (lambda () (filter-map (lambda (a b c) (+ a b c)) cyc1 cyc2 cyc3))))
(define r-amap3 (append-map (lambda (a b c) (list a (+ b c))) '(1 2) '(10 20) '(100 200)))
(define r-amap!-3 (append-map! (lambda (a b c) (list a (+ b c))) '(1 2) '(10 20) '(100 200)))
(define r-map!-3 (map! + (list 1 2 3) '(10 20 30) '(100 200 300)))
(define r-pfe3
  (let ((acc '()))
    (pair-for-each (lambda (p1 p2 p3) (set! acc (cons (+ (car p1) (car p2) (car p3)) acc)))
                   '(1 2 3) '(10 20 30) '(100 200 300))
    (reverse acc)))

;; 4. any / every / list-index / count / list= (3-list, mixed cyclic, all-cyclic)
(define r-any3 (any (lambda (a b c) (and (= (+ a b c) 222) 'hit)) '(1 2 3) '(10 20 30) '(100 200 300)))
(define r-any-mixed (any (lambda (a b c) (and (= c 3) (+ a b c))) cyc1 cyc2 '(1 2 3 4)))
(define r-any-all-cyc (catch-key (lambda () (any (lambda (a b c) #f) cyc1 cyc2 cyc3))))
(define r-every3 (every (lambda (a b c) (< a b c)) '(1 2 3) '(10 20 30) '(100 200 300)))
(define r-every-all-cyc (catch-key (lambda () (every (lambda (a b c) #t) cyc1 cyc2 cyc3))))
(define r-lidx3 (list-index (lambda (a b c) (= (+ a b c) 333)) '(1 2 3) '(10 20 30) '(100 200 300)))
(define r-lidx-all-cyc (catch-key (lambda () (list-index (lambda (a b c) #f) cyc1 cyc2 cyc3))))
(define r-cnt3 (count (lambda (a b c) (even? (+ a b c))) '(1 2 3 4) '(10 20 30 40) '(101 200 301 400)))
(define r-cnt-all-cyc (catch-key (lambda () (count (lambda (a b c) #t) cyc1 cyc2 cyc3))))
(define r-list= (list (list= = '(1 2 3) '(1 2 3) '(1 2 3))
                      (list= = '(1 2 3) '(1 2 3) '(1 2 4))))

(write (list r-map3 r-map4 r-map-order r-foreach3 r-map-mixed r-fe-mixed r-map-all-cyc r-fe-all-cyc
             r-fold3 r-fold-mixed r-fold-all-cyc r-foldr3
             r-fmap3 r-fmap-mixed r-fmap-all-cyc r-amap3 r-amap!-3 r-map!-3 r-pfe3
             r-any3 r-any-mixed r-any-all-cyc r-every3 r-every-all-cyc
             r-lidx3 r-lidx-all-cyc r-cnt3 r-cnt-all-cyc r-list=))
(newline)
