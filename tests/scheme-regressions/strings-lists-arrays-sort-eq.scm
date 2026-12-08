(use-modules (srfi srfi-1) (srfi srfi-4) (srfi srfi-13) (srfi srfi-14)
             ((srfi srfi-60) #:select (rotate-bit-field reverse-bit-field list->integer integer->list))
             (ice-9 weak-vector) (oop goops))

(define (assert-eq name got expected)
  (if (not (equal? got expected))
      (begin
        (display "FAIL: ") (display name)
        (display " got=") (write got)
        (display " expected=") (write expected)
        (newline)
        (exit 1))))

(define (assert-err name expected-key thunk)
  (let ((res (catch #t
               (lambda () (cons 'ok (thunk)))
               (lambda (key . args) (cons 'err key)))))
    (if (not (and (eq? (car res) 'err)
                  (or (not expected-key) (eq? (cdr res) expected-key))))
        (begin
          (display "FAIL-ERR: ") (display name)
          (display " got=") (write res)
          (display " expected-key=") (write expected-key)
          (newline)
          (exit 1)))))

;; R122-R125: SRFI-13/14 & chars
(assert-err "string-join-bad-grammar" 'wrong-type-arg
            (lambda () (string-join '("a" "b") "," 'bogus)))
(assert-eq "string-reverse!-unspec"
           (unspecified? (string-reverse! (string-copy "abc"))) #t)
(assert-eq "string-tokenize-strict-cs"
           (catch 'wrong-type-arg
             (lambda () (string-tokenize "a b" #\space))
             (lambda args 'ok))
           'ok)
(assert-eq "srfi13-string-map-nonchar"
           (catch 'misc-error
             (lambda () (string-map (lambda (c) 42) "ab"))
             (lambda args 'ok))
           'ok)
(assert-eq "srfi14-ucs-range-bignum-noerr"
           (char-set-contains? (ucs-range->char-set 65 (ash 1 80) #f) #\A)
           #t)
(assert-err "srfi14-cursor-next-nonmember" 'misc-error
            (lambda () (char-set-cursor-next (char-set #\a) (char->integer #\b))))
(assert-err "srfi14-end-of-cursor-type" 'wrong-type-arg
            (lambda () (end-of-char-set? 'not-an-int)))
(assert-eq "char-print-bs" (call-with-output-string (lambda (p) (write #\bs p))) "#\\bs")
(assert-eq "char-print-cr" (call-with-output-string (lambda (p) (write #\cr p))) "#\\cr")
(assert-eq "char-print-np" (call-with-output-string (lambda (p) (write #\np p))) "#\\np")
(assert-eq "char-print-bel" (call-with-output-string (lambda (p) (write #\bel p))) "#\\bel")
(assert-eq "char-print-vt" (call-with-output-string (lambda (p) (write #\vt p))) "#\\vt")

;; R126-R129: Lists & SRFI-1 cycle detection / semantics
(let ((cyc (list 1 2 3)))
  (set-cdr! (cddr cyc) cyc)
  (assert-eq "list-ref-cycle-huge" (list-ref cyc 1000000000000) 2)
  (assert-eq "list-tail-cycle-huge" (car (list-tail cyc 1000000000000)) 2)
  (assert-err "memq-cycle" 'wrong-type-arg (lambda () (memq 99 cyc)))
  (assert-err "member-cycle" 'wrong-type-arg (lambda () (member 99 cyc)))
  (assert-err "member-pred-cycle" 'wrong-type-arg (lambda () (member 99 cyc =)))
  (assert-err "fold-cycle" 'wrong-type-arg (lambda () (fold + 0 cyc)))
  (assert-err "filter-cycle" 'wrong-type-arg (lambda () (filter odd? cyc)))
  (assert-err "find-cycle" 'wrong-type-arg (lambda () (find (lambda (x) #f) cyc)))
  (assert-err "any-cycle" 'wrong-type-arg (lambda () (any (lambda (x) #f) cyc)))
  (assert-err "every-cycle" 'wrong-type-arg (lambda () (every (lambda (x) #t) cyc)))
  (assert-err "drop-right!-cyc-0" 'wrong-type-arg (lambda () (drop-right! cyc 0)))
  (assert-err "take-while-cyc" 'wrong-type-arg (lambda () (take-while (lambda (x) #t) cyc))))

(assert-err "list-head-cap" 'out-of-range (lambda () (list-head '(1 2) 100000000)))
(assert-err "split-at-cap" 'out-of-range (lambda () (split-at '(1 2) 100000000)))
(assert-err "list-tabulate-cap" 'out-of-range (lambda () (list-tabulate 100000000 (lambda (x) x))))
(assert-err "iota-cap" 'out-of-range (lambda () (iota 100000000)))
(assert-err "drop-right-atom" 'wrong-type-arg (lambda () (drop-right 42 0)))
(assert-err "drop-right-dotted" 'wrong-type-arg (lambda () (drop-right (cons 1 2) 0)))
(assert-eq "drop-right!-atom-0" (drop-right! 42 0) 42)
(assert-eq "drop-right!-dotted-0" (drop-right! (cons 1 2) 0) '(1 . 2))
(let ((log '()))
  (delete-duplicates '(1 2 3) (lambda (a b) (set! log (cons (list a b) log)) #f))
  (assert-eq "delete-duplicates-order" (reverse log) '((1 2) (1 3) (2 3))))
(let ((x (list 1 2 3)))
  (assert-eq "lset-diff!-id" (eq? x (lset-difference! = x)) #t))
(let ((orig (cons 1 (cons 2 3))))
  (assert-err "remove!-no-mut-on-improper" 'wrong-type-arg (lambda () (remove! odd? orig)))
  (assert-eq "remove!-preserved" orig '(1 2 . 3)))

;; R130: SRFI-60 fast negative bignum bit ops & O(N) list->integer
(let ((neg-big (- (ash 1 4000))))
  (assert-eq "rotate-neg-big"
             (rotate-bit-field neg-big 3 4005 4020)
             neg-big)
  (assert-eq "reverse-neg-big"
             (reverse-bit-field neg-big 4005 4020)
             neg-big)
  (assert-eq "rotate-neg-low"
             (rotate-bit-field -2 1 0 4)
             -3)
  (assert-eq "reverse-neg-low"
             (reverse-bit-field -2 0 4)
             -9))
(assert-eq "list->integer-big"
           (list->integer (cons #t (make-list 1000 #f)))
           (ash 1 1000))
(assert-eq "integer->list-neg"
           (integer->list -5 4)
           '(#t #f #t #t))
(assert-eq "ash-bignum-shift-neg" (ash 100 (- (ash 1 80))) 0)
(assert-eq "ash-bignum-shift-neg-neg" (ash -100 (- (ash 1 80))) -1)
(assert-eq "logbit?-bignum-idx" (logbit? (ash 1 80) -1) #t)
(assert-eq "logbit?-bignum-idx-pos" (logbit? (ash 1 80) 42) #f)

;; R131: Vectors & Weak vectors
(assert-eq "make-weak-vector-default" (unspecified? (vector-ref (make-weak-vector 2) 0)) #t)
(assert-eq "weak-key-alist-default-size" (vector-length (make-weak-key-alist-vector)) 31)
(assert-eq "weak-val-alist-default-size" (vector-length (make-weak-value-alist-vector)) 31)
(assert-eq "doubly-weak-alist-default-size" (vector-length (make-doubly-weak-alist-vector)) 31)

;; R132-R135: Uniform vectors, bitvectors, arrays
(assert-eq "bv-truthy-make" (bitvector->list (make-bitvector 3 'yes)) '(#t #t #t))
(assert-eq "bv-truthy-ctor" (bitvector->list (bitvector 1 #f 'a)) '(#t #f #t))
(assert-eq "bv-truthy-list" (bitvector->list (list->bitvector '(0 #f "x"))) '(#t #f #t))
(let* ((bv (bitvector #t #f #t #f))
       (sh (make-shared-array bv (lambda (i) (list (+ i 1))) 2)))
  (assert-eq "bv-shared-ref" (bitvector-ref sh 1) #t)
  (assert-eq "bv-shared-count" (bit-count #t sh) 1)
  (bitvector-set! sh 0 'truthy)
  (assert-eq "bv-shared-set!" (bitvector-ref bv 1) #t))
(assert-eq "list->array-lbnd"
           (array-dimensions (list->array '(1 2) '((10 20) (30 40))))
           '((1 2) (2 3)))
(assert-eq "d2u-f32" (array-type (dimensions->uniform-array 2 1.0)) 'f32)
(assert-eq "d2u-f64" (array-type (dimensions->uniform-array 2 1/3)) 'f64)
(assert-err "d2u-s" 'wrong-type-arg (lambda () (dimensions->uniform-array 2 's)))
(assert-eq "array-proto-vec" (array-prototype #(1 2)) '())
(assert-eq "array-proto-str" (array-prototype "ab") #\a)
(assert-eq "array-proto-f64" (array-prototype (f64vector 1.0)) 1/3)
(assert-eq "array-contents-2d" (array-contents (make-array 5 2 3)) #(5 5 5 5 5 5))
(assert-eq "array-contents-trans" (array-contents (transpose-array (make-array 5 2 3) 1 0)) #f)
(assert-err "array-type-enc" 'wrong-type-arg (lambda () (array-type (enclose-array (make-array 0 2 2) 1))))
(assert-err "enclose-0d" 'wrong-number-of-args (lambda () (enclose-array (make-array 42))))
(let ((v (make-u8vector 4 0))
      (p (open-input-string "ABCD")))
  (assert-eq "uvec-read-n" (uniform-vector-read! v p) 4)
  (assert-eq "uvec-read-v" (u8vector->list v) '(65 66 67 68))
  (assert-eq "uvec-write" (call-with-output-string (lambda (op) (uniform-vector-write v op 1 3))) "BC"))
(let ((a (make-typed-array 'u8 0 2 2))
      (p (open-input-string "ABCD")))
  (assert-eq "uarr-read-n" (uniform-array-read! a p) 4)
  (assert-eq "uarr-read-a" (array->list a) '((65 66) (67 68)))
  (assert-eq "uarr-write-trans"
             (call-with-output-string (lambda (op) (uniform-array-write (transpose-array a 1 0) op)))
             "ACBD"))
;; Empty dim short-circuit on transposed empty array (previously hung/failed)
(let ((e1 (transpose-array (make-array 0 '(0 1000000) '(0 -1)) 0 1))
      (e2 (transpose-array (make-array 0 '(0 1000000) '(0 -1)) 0 1)))
  (assert-eq "empty-arr-equal" (equal? e1 e2) #t)
  (array-fill! e1 99)
  (array-copy! e1 e2))
(assert-eq "f64-nan-equal" (equal? (f64vector +nan.0) (f64vector +nan.0)) #t)
(assert-eq "f64-signed-zero-neq" (equal? (f64vector 0.0) (f64vector -0.0)) #f)

;; R136-R140: Sort & Eq
(let ((a (make-array 0 '(1 3))))
  (array-set! a 3 1) (array-set! a 1 2) (array-set! a 2 3)
  (assert-eq "rvsort!-unspec" (unspecified? (restricted-vector-sort! a < 0 3)) #t)
  (assert-eq "rvsort!-sorted" (array->list a) '(1 2 3)))
(assert-err "sort-enclosed" 'wrong-type-arg (lambda () (sort (enclose-array (make-array 0 2 2) 1) <)))
(let ((l1 (list 1 3)) (l2 (list 2 4)))
  (let ((res (merge l1 l2 (lambda (a b) (set-cdr! l1 '(99)) (< a b)))))
    (assert-eq "merge-snapshot" res '(1 2 3 4))))

;; GOOPS equal? inside hash table (NoGcScope safety!)
(define-class <w7-box> () (v #:init-keyword #:v #:getter w7-v))
(define-method (equal? (a <w7-box>) (b <w7-box>))
  (equal? (w7-v a) (w7-v b)))
(let ((ht (make-hash-table))
      (b1 (make <w7-box> #:v 42))
      (b2 (make <w7-box> #:v 42)))
  (assert-eq "goops-equal" (equal? b1 b2) #t)
  (hash-set! ht "k" 123)
  (assert-eq "hash-ref-after-goops-equal" (hash-ref ht "k") 123))

(display "PASS\n")
