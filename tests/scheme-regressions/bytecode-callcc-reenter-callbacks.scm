;; Regression found by 3-engine differential fuzzer:
;; call/cc re-entry captured inside call-with-output-string, hash-for-each, and sort
;; when the caller itself is compiled to bytecode (or JIT).
(define (test-outstr)
  (let ((saved #f) (n 0) (res '()))
    (let ((s (call-with-output-string
               (lambda (p)
                 (display "A" p)
                 (display (call/cc (lambda (k) (if (not saved) (set! saved k)) "1")) p)
                 (display "Z" p)))))
      (set! res (cons s res))
      (set! n (+ n 1))
      (if (= n 1) (saved "2") (reverse res)))))

(define (test-hash)
  (let ((ht (make-hash-table 7)) (saved #f) (n 0) (acc 0))
    (hash-set! ht 'a 2) (hash-set! ht 'b 2) (hash-set! ht 'c 2)
    (hash-for-each (lambda (k v)
                     (set! acc (+ acc v))
                     (call/cc (lambda (cc) (if (not saved) (set! saved cc)) #t)))
                   ht)
    (set! n (+ n 1))
    (if (= n 1) (saved #t) (list n acc))))

(define (test-sort)
  (let ((saved #f) (n 0) (out '()))
    (let ((res (sort (list 4 1 3 2)
                     (lambda (a b)
                       (call/cc (lambda (k)
                                  (if (not saved) (set! saved k))
                                  (< a b)))))))
      (set! out (cons res out))
      (set! n (+ n 1))
      (if (= n 1) (saved #f) (reverse out)))))

;; Warm each function twice so it runs under bytecode/JIT, and check both calls
(write (list (test-outstr) (test-outstr)
             (test-hash) (test-hash)
             (test-sort) (test-sort)))
(newline)
