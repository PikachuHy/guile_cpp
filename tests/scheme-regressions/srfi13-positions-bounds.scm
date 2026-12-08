;; Review Round 24: src/srfi13_14.cpp arg positions, string-replace irritants, string-xcopy! subr/bounds, string-hash bignum bound

(use-modules (srfi srfi-13))

(define (err-pos thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr msg margs . r)
      (list k subr (if (pair? margs) (car margs) #f)))))

(define (err-irritant thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr msg margs data)
      (list k subr data))))

;; 1. 2nd string argument type errors must report position 2 (not 1)
(write (list 'srfi13-pos2
             (err-pos (lambda () (string-contains "abc" 42)))
             (err-pos (lambda () (string-contains-ci "abc" 42)))
             (err-pos (lambda () (string-prefix? "a" 42)))
             (err-pos (lambda () (string-suffix-length "a" 42)))
             (err-pos (lambda () (string= "a" 42)))
             (err-pos (lambda () (string-ci< "a" 42)))
             (err-pos (lambda () (string-compare "a" 42 values values values)))))
(newline)

;; 2. string-replace must report the exact out-of-range index as irritant
(write (list 'string-replace-irritants
             (err-irritant (lambda () (string-replace "abc" "xy" -1 2)))
             (err-irritant (lambda () (string-replace "abc" "xy" 0 99)))
             (err-irritant (lambda () (string-replace "abc" "xy" 2 1)))
             (err-irritant (lambda () (string-replace "abc" "xy" 0 2 -1 1)))
             (err-irritant (lambda () (string-replace "abc" "xy" 0 2 0 77)))
             (err-irritant (lambda () (string-replace "abc" "xy" 0 2 2 1)))))
(newline)

;; 3. string-xcopy! must report its own subr name, validate tstart, and handle empty copy
(let ((dst (string-copy "abcd")))
  (string-xcopy! dst 1 "xy" 0 0)
  (write (list 'string-xcopy!-contracts
               dst
               (err-pos (lambda () (string-xcopy! dst 0 "xy" "bad")))
               (err-irritant (lambda () (string-xcopy! dst 0 "xy" 5 2)))
               (err-irritant (lambda () (string-xcopy! dst 10 "xy" 0 1))))))
(newline)

;; 4. string-hash and string-hash-ci accept exact positive bignum bound
(let ((h1 (string-hash "hello" (ash 1 100)))
      (h2 (string-hash-ci "HeLLo" (ash 1 100)))
      (h3 (string-hash-ci "hello" (ash 1 100))))
  (write (list 'string-hash-bignum
               (and (integer? h1) (>= h1 0) (< h1 (ash 1 100)))
               (= h2 h3))))
(newline)
