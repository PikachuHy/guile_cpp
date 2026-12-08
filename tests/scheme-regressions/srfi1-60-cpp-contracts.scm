;; Review Round 21: src/srfi1_60.cpp C++ primitives (concatenate! cycle guard, rotate-bit-field bignum count & irritants, fifth..tenth, GC roots)

(use-modules (srfi srfi-1) (srfi srfi-60))

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k . a)
      (list k (if (pair? a) (car a) #f)
              (if (and (pair? a) (pair? (cdr a)) (pair? (cddr a)) (pair? (cdddr a)))
                  (cadddr a)
                  #f)))))

;; 1. rotate-bit-field bignum count & exact out-of-range irritant for end < start
(write (list 'srfi60-bit-fields
             (rotate-bit-field #b1011 (ash 1 100) 0 4)
             (rotate-bit-field #b1011 (+ (ash 1 100) 1) 0 4)
             (rotate-bit-field #b1011 (- (+ (ash 1 100) 1)) 0 4)
             (rotate-bit-field #b1011 1 2 2)
             (err-info (lambda () (rotate-bit-field #b1011 1 5 2)))
             (err-info (lambda () (rotate-bit-field #b1011 1 -1 2)))
             (err-info (lambda () (reverse-bit-field #b1011 5 2)))
             (err-info (lambda () (reverse-bit-field #b1011 -1 2)))))
(newline)

;; 2. fifth..tenth must throw wrong-type-arg on non-pair / short / improper list
(write (list 'srfi1-nth-contracts
             (fifth '(1 2 3 4 5))
             (tenth '(1 2 3 4 5 6 7 8 9 10))
             (car (err-info (lambda () (fifth 42))))
             (car (err-info (lambda () (fifth '(1 2 3)))))
             (car (err-info (lambda () (fifth '(1 2 . 3)))))
             (car (err-info (lambda () (tenth '(1 2 3 4 5 6 7 8 9)))))))
(newline)

;; 3. concatenate! with shared-suffix non-final lists must reject cleanly without hanging or mutating
(let* ((a (list 1 2))
       (b (cdr a))
       (e1 (car (err-info (lambda () (concatenate! (list a a (list 3)))))))
       (e2 (car (err-info (lambda () (concatenate! (list a b (list 3))))))))
  (write (list 'concatenate!-shared-suffix e1 e2 a b)))
(newline)

;; 4. GC rooting in integer->list, split-at, alist-copy, srfi-1 list-copy
(let ((bits (integer->list #b101101 8))
      (ac (alist-copy '((a . 1) (b . 2) (c . 3))))
      (lc (list-copy '(1 2 3 . 4))))
  (call-with-values (lambda () (split-at '(a b c d e) 3))
    (lambda (h t)
      (write (list 'srfi1-60-gc
                   (= (list->integer bits) #b101101)
                   (equal? ac '((a . 1) (b . 2) (c . 3)))
                   (equal? lc '(1 2 3 . 4))
                   (equal? h '(a b c))
                   (equal? t '(d e)))))))
(newline)
