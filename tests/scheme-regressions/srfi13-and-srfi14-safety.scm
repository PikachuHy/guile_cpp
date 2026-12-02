;; Regression: SRFI-13/14 SIGSEGV fixes, xsubstring bounds (no SIGABRT),
;; ucs-range->char-set(!) validation, read-only string protection, and char-set aliasing.
(use-modules (srfi srfi-13) (srfi srfi-14))
(define (err-key thunk) (catch #t thunk (lambda (k . a) k)))

;; 1. Six former SIGSEGV / SIGABRT crashers must raise catchable Scheme errors
(define r-crashes
  (list (symbol? (err-key (lambda () (char-set-diff+intersection! (char-set #\a) (char-set #\b) 42))))
        (symbol? (err-key (lambda () (char-set-unfold null? car cdr '() 42))))
        (symbol? (err-key (lambda () (string-join '("a" "b") 42))))
        (symbol? (err-key (lambda () (string-unfold null? car cdr '() 42))))
        (symbol? (err-key (lambda () (string-unfold-right null? car cdr '() 42))))
        (symbol? (err-key (lambda () (xsubstring "abc" 0 3 10))))
        (symbol? (err-key (lambda () (xsubstring "abcd" 0 4 3 1))))
        (symbol? (err-key (lambda () (xsubstring "abcd" 0 4 0 100))))))

;; 2. ucs-range->char-set(!) bounds & error? flag
(define r-ucs
  (list (err-key (lambda () (ucs-range->char-set! -5 0 #f (char-set))))
        (err-key (lambda () (ucs-range->char-set 0 1000 #t)))))

;; 3. Read-only string protection in mutating SRFI-13 ops
(define r-ro
  (let ((ro (substring/read-only "abc" 0)))
    (list (err-key (lambda () (string-upcase! ro)))
          (err-key (lambda () (string-downcase! ro)))
          (err-key (lambda () (string-titlecase! ro)))
          (err-key (lambda () (string-reverse! ro)))
          (err-key (lambda () (string-copy! ro 0 "x")))
          (err-key (lambda () (string-map! char-upcase ro)))
          ro)))

;; 4. string-pad char check, string-join grammar, negative hash bound, aliasing diff+intersection!
(define r-misc
  (let* ((cs (char-set #\a #\b))
         (di (call-with-values (lambda () (char-set-diff+intersection! cs cs))
               (lambda (d i) (list (char-set-size d) (char-set-size i))))))
    (list (symbol? (err-key (lambda () (string-pad "ab" 5 42))))
          (symbol? (err-key (lambda () (string-join '("a" "b") "," 'bogus))))
          (symbol? (err-key (lambda () (string-hash "abc" -5))))
          di)))

(write (list r-crashes r-ucs r-ro r-misc))
(newline)
