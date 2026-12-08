;; Reproduces:
;; 1. call/cc captured inside dynamic-wind after thunk during unwind (src/eval.cpp:560-666)
;; 2. cond SRFI-61 call/cc inside guard predicate (src/eval.cpp:1511-1517)
;; 3. SRFI-1 map / for-each breaking call/cc re-entry (src/srfi1_60.cpp:275-785)
;; 4. hash-ref key_match asymmetry for shared string array stored in table looked up by string (src/hashtab.cpp:245)
;; 5. assq-ref / assv-ref / assoc-ref / assq-set! / assq-remove! hang on cyclic alist (src/list.cpp:642-678)

(use-modules (srfi srfi-1))

;; 1. call/cc captured inside dynamic-wind after thunk during unwind
(define dynwind-callcc-in-after
  (let ((k1 #f) (k2 #f) (log '()) (step 0))
    (define (rec x) (set! log (cons x log)))
    (call/cc (lambda (exit)
      (dynamic-wind
        (lambda () (rec 'in))
        (lambda ()
          (call/cc (lambda (k) (set! k1 k)))
          (rec 'body)
          (if (= step 0)
              (begin (set! step 1) (exit 'first))))
        (lambda ()
          (rec 'out)
          (if (= step 1)
              (call/cc (lambda (k) (set! k2 k) (rec 'cap-after))))))))
    (if (= step 1)
        (begin (set! step 2) (k2 'resume-after)))
    (reverse log)))

;; 2. cond SRFI-61 call/cc inside guard predicate
(define cond-srfi61-callcc
  (let ((saved #f) (n 0))
    (let ((r (cond
               (1 (lambda (x) (call/cc (lambda (k) (set! saved k) #t)))
                => (lambda (x) (set! n (+ n 1)) (list n x))))))
      (if (< n 2) (saved #t) r))))

;; 3. SRFI-1 map & for-each call/cc re-entry
(define srfi1-map-callcc
  (let ((saved #f) (res '()))
    (let ((out (map (lambda (x)
                      (if (= x 2)
                          (call/cc (lambda (k) (if (not saved) (set! saved k)) x))
                          x))
                    (list 1 2 3))))
      (set! res (cons out res))
      (if (= (length res) 1)
          (saved 20)
          (reverse res)))))

(define srfi1-for-each-callcc
  (let ((saved #f) (log '()) (done #f))
    (for-each (lambda (x)
                (set! log (cons x log))
                (if (= x 2)
                    (call/cc (lambda (k) (if (not saved) (set! saved k))))))
              (list 1 2 3))
    (if (not done)
        (begin (set! done #t) (saved #f))
        (reverse log))))

;; 4. hash-ref key_match asymmetry on shared string array stored in hash table
(define hash-shared-str-reverse
  (let* ((a (make-shared-array "abcdef" (lambda (i) (list (+ i 1))) 3))
         (ht (make-hash-table)))
    (hash-set! ht a 'ok)
    (list (equal? a "bcd")
          (= (hash a 100) (hash "bcd" 100))
          (hash-ref ht "bcd"))))

;; 5. Cyclic alist in assq-ref / assq-set! / assq-remove!
(define cyclic-alist-errs
  (let ((c (list (cons 'a 1))))
    (set-cdr! c c)
    (list (catch #t (lambda () (assq-ref c 'b) 'no-err) (lambda (k . a) k))
          (catch #t (lambda () (assq-set! c 'b 2) 'no-err) (lambda (k . a) k))
          (catch #t (lambda () (assq-remove! c 'b) 'no-err) (lambda (k . a) k)))))

(write (list dynwind-callcc-in-after
             cond-srfi61-callcc
             srfi1-map-callcc
             srfi1-for-each-callcc
             hash-shared-str-reverse
             cyclic-alist-errs))
(newline)
