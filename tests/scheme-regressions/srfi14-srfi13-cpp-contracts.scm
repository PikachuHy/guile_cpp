;; Review Round 23: src/srfi13_14.cpp SRFI-14 & SRFI-13 C++ primitive contracts and GC rooting

(use-modules (srfi srfi-13) (srfi srfi-14))

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k . a)
      (list k (if (pair? a) (car a) #f)
              (if (and (pair? a) (pair? (cdr a)) (pair? (cddr a)) (pair? (caddr a)))
                  (car (caddr a))
                  #f)))))

;; 1. char-set= and char-set<= must validate trailing args even after early mismatch
(write (list 'char-set-cmp-validation
             (car (err-info (lambda () (char-set= char-set:digit char-set:letter 42))))
             (car (err-info (lambda () (char-set<= char-set:full char-set:empty 42))))))
(newline)

;; 2. string-copy! must report position 3 (not 1) when source is not a string, and handle empty copy cleanly
(let ((dst (string-copy "abcd")))
  (string-copy! dst 0 "" 0 0)
  (write (list 'string-copy!-contracts
               dst
               (err-info (lambda () (string-copy! dst 0 123)))
               (car (err-info (lambda () (string-copy! dst 5 "x")))))))
(newline)

;; 3. char-set-*! mutators must validate all args before mutating target char-set
(let ((cs1 (char-set #\x))
      (cs2 (char-set #\x))
      (cs3 (char-set #\x))
      (cs4 (char-set #\x #\y))
      (cs5 (char-set #\x)))
  (let ((e1 (car (err-info (lambda () (list->char-set! (list #\a 42) cs1)))))
        (e2 (car (err-info (lambda () (char-set-union! cs2 char-set:digit 42)))))
        (e3 (car (err-info (lambda () (char-set-adjoin! cs3 #\a 42)))))
        (e4 (car (err-info (lambda () (char-set-delete! cs4 #\x 42)))))
        (e5 (car (err-info (lambda () (char-set-xor! cs5 char-set:digit 42))))))
    (write (list 'char-set-atomic-mutators
                 e1 (char-set= cs1 (char-set #\x))
                 e2 (char-set= cs2 (char-set #\x))
                 e3 (char-set= cs3 (char-set #\x))
                 e4 (char-set= cs4 (char-set #\x #\y))
                 e5 (char-set= cs5 (char-set #\x))))))
(newline)

;; 4. char-set-hash accepts large exact positive bignum bound; char-set->list and diff+intersection under GC
(let ((h (char-set-hash char-set:ascii (ash 1 100)))
      (lst (char-set->list (char-set #\a #\b #\c))))
  (call-with-values (lambda () (char-set-diff+intersection (char-set #\a #\b #\c) (char-set #\b #\d)))
    (lambda (d i)
      (write (list 'char-set-hash-and-gc
                   (and (integer? h) (>= h 0) (< h (ash 1 100)))
                   (equal? lst '(#\a #\b #\c))
                   (char-set= d (char-set #\a #\c))
                   (char-set= i (char-set #\b)))))))
(newline)
