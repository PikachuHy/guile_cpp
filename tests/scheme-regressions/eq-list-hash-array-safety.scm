;; Regression: numbers, eq/list/array/string safety checks verified against GNU Guile 1.8.8.
(define (err-key thunk) (catch #t thunk (lambda (k . a) k)))

(define r-mag (number->string (magnitude -0.0)))
(define r-eq-sym (err-key (lambda () (= 'foo 'foo))))
(define r-max-nan (err-key (lambda () (max +nan.0 1 'foo))))
(define r-expt-c (= (expt 0+1i (expt 2 100)) 1))
(define r-eq-arr (list (equal? "" #()) (equal? #(1 2) #u8(1 2))))
(define r-memq-dot (err-key (lambda () (memq 'a '(a . b)))))

(define r-ro-str
  (let* ((s (string-copy "abc"))
         (r (substring/read-only s 0 3)))
    (string-set! s 0 #\Z)
    (list r (symbol? (err-key (lambda () (array-set! r #\Q 0)))))))

(define r-arr-bounds
  (list (symbol? (err-key (lambda () (array-copy! (make-array 1 10) (make-array 0 2)))))
        (symbol? (err-key (lambda () (array-map! (make-array 0 5) + (make-array 1 2)))))
        (symbol? (err-key (lambda () (make-shared-array #(10 20 30) (lambda (i j) (list (+ 1 (- i j)))) 3 3))))
        (symbol? (err-key (lambda () (make-array 0 '(1)))))
        (symbol? (err-key (lambda () (transpose-array #2((1 2) (3 4)) -1 0))))))

(write (list r-mag r-eq-sym r-max-nan r-expt-c r-eq-arr r-memq-dot r-ro-str r-arr-bounds))
(newline)
