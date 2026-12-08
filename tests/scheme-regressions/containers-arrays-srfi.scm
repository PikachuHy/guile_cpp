(use-modules (srfi srfi-1) (srfi srfi-13) (srfi srfi-14) (ice-9 weak-vector))

(define (catch-key thunk)
  (catch #t
    (lambda () (list 'ok (thunk)))
    (lambda (key . args) (list 'err key))))

;; 1. copy-tree on nested vector under allocation pressure (write barrier + HandleScope)
(let* ((inner (list 1 2 3))
       (v (vector inner (vector (cons 4 5) (list 6 7))))
       (cp (copy-tree v)))
  (set-car! inner 99)
  (let loop ((i 0) (acc '()))
    (if (< i 2000) (loop (+ i 1) (cons i acc)) #t))
  (gc)
  (write (list 'copy-tree (equal? cp (vector '(1 2 3) (vector '(4 . 5) '(6 7))))))
  (newline))

;; 2. Reentrant hash-create-handle!, hash-set!, hash-remove!, hashx-* under rehash
(let ((ht (make-hash-table 3)))
  (let ((k1 (cons 'a 1))
        (k2 (cons 'b 2)))
    (hash-set! ht k1 'v1)
    (hash-set! ht k2 'v2)
    (let* ((reentered #f)
           (assoc-fn (lambda (k alist)
                       (if (not reentered)
                           (begin
                             (set! reentered #t)
                             (let loop ((i 0))
                               (if (< i 40)
                                   (begin
                                     (hash-set! ht (list 'pad i) i)
                                     (loop (+ i 1)))))))
                       (assoc k alist)))
           (h-fn (lambda (k sz) (modulo (hash k sz) sz))))
      (let ((h (hashx-create-handle! h-fn assoc-fn ht '(target) 'init)))
        (set! reentered #f)
        (hashx-set! h-fn assoc-fn ht '(target) 'updated)
        (set! reentered #f)
        (let ((rem (hashx-remove! h-fn assoc-fn ht '(target))))
          (write (list 'hashx-reentrant
                       (pair? h)
                       (equal? rem '((target) . updated))
                       (hash-ref ht '(target) 'gone)
                       (hash-ref ht k1 #f)))
          (newline))))))

;; 3. Enclosed-array propagation through make-shared-array & transpose-array
(let* ((a (make-array 0 2 3))
       (ea (enclose-array a 1)))
  (array-set! a 11 0 0)
  (array-set! a 22 0 1)
  (array-set! a 33 1 2)
  (let* ((sa (make-shared-array ea (lambda (i) (list i)) 2))
         (ta (transpose-array ea 0))
         (sa-row0 (array-ref sa 0))
         (ta-row1 (array-ref ta 1)))
    (write (list 'enclosed-shared
                 (array? sa-row0)
                 (array-ref sa-row0 1)
                 (array? ta-row1)
                 (array-ref ta-row1 2)))
    (newline)))

;; 4. Huge make-hash-table / string-pad / expt catchable errors
(write (list 'huge-allocs
             (car (catch-key (lambda () (make-hash-table 2000000000))))
             (car (catch-key (lambda () (make-weak-key-hash-table 2000000000))))
             (car (catch-key (lambda () (string-pad "x" 2000000000))))
             (car (catch-key (lambda () (expt 3 10000000000))))))
(newline)

;; 5. Extreme shared-array bounds & 0-stride hash (no signed overflow / hang)
(let* ((base (make-vector 1 'ok))
       (big 4611686018427387900)
       (sa (make-shared-array base (lambda (i) '(0)) (list (- big) big))))
  (write (list 'extreme-array
               (array-ref sa 0)
               (array-in-bounds? sa 0)
               (array-in-bounds? sa (expt 2 100))
               (array-in-bounds? sa (- (expt 2 100)))
               (integer? (hash sa 1000))))
  (newline))

;; 6. array-type on weak-vector & array-equal? distinction
(let ((wv (make-weak-vector 3 1))
      (v (vector 1 1 1)))
  (write (list 'weak-vec-array (array-type wv) (array-equal? wv v)))
  (newline))

;; 7. Bitvector strict boolean checks
(let ((bv (make-bitvector 4 #f)))
  (write (list 'bitvector-bool
               (car (catch-key (lambda () (bitvector-set! bv 0 1))))
               (car (catch-key (lambda () (bitvector-fill! bv 1))))
               (car (catch-key (lambda () (bit-count 1 bv))))
               (car (catch-key (lambda () (bit-position 1 bv 0))))
               (car (catch-key (lambda () (bit-set*! bv #*1010 1))))
               (car (catch-key (lambda () (bit-count* bv #*1010 1))))))
  (newline))

;; 8. string->number extreme negative exponent (no INT64_MIN UBSan)
(write (list 'extreme-exp (string->number "1e-9223372036854775808")))
(newline)

;; 9. SRFI-1 circular and improper list guards
(let ((cyc (list 1 2 3))
      (imp (cons 1 2)))
  (set-cdr! (cddr cyc) cyc)
  (write (list 'srfi1-guards
               (car (catch-key (lambda () (last cyc))))
               (car (catch-key (lambda () (take-right cyc 1))))
               (car (catch-key (lambda () (drop-right cyc 1))))
               (car (catch-key (lambda () (drop-right! cyc 1))))
               (car (catch-key (lambda () (alist-copy cyc))))
               (car (catch-key (lambda () (append-reverse cyc '()))))
               (car (catch-key (lambda () (concatenate cyc))))
               (car (catch-key (lambda () (concatenate! cyc))))
               (car (catch-key (lambda () (alist-copy imp))))))
  (newline))

;; 10. SRFI-13/14 improper/circular lists, xsubstring extreme range, and empty char-set HO validation
(let ((cyc (list #\a #\b))
      (scyc (list "a" "b")))
  (set-cdr! (cdr cyc) cyc)
  (set-cdr! (cdr scyc) scyc)
  (write (list 'srfi13-14-guards
               (car (catch-key (lambda () (list->char-set cyc))))
               (car (catch-key (lambda () (list->char-set! cyc (char-set)))))
               (car (catch-key (lambda () (reverse-list->string cyc))))
               (car (catch-key (lambda () (string-join scyc ","))))
               (car (catch-key (lambda () (string-concatenate scyc))))
               (car (catch-key (lambda () (string-concatenate-reverse scyc))))
               (car (catch-key (lambda () (xsubstring "ab" -4611686018427387900 4611686018427387900))))
               (car (catch-key (lambda () (char-set-for-each 42 char-set:empty))))
               (car (catch-key (lambda () (char-set-map 42 char-set:empty))))
               (car (catch-key (lambda () (char-set-fold 42 0 char-set:empty))))
               (car (catch-key (lambda () (char-set-every 42 char-set:empty))))
               (car (catch-key (lambda () (char-set-any 42 char-set:empty))))
               (car (catch-key (lambda () (char-set-count 42 char-set:empty))))
               (car (catch-key (lambda () (char-set-filter 42 char-set:empty))))
               (car (catch-key (lambda () (char-set-filter! 42 char-set:empty (char-set)))))))
  (newline))
