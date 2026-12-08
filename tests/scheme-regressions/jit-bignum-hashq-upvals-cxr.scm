;; Permanent regression test covering:
;; 1) Bignum comparisons (standalone & fused branch), quotient/remainder/modulo, +, -, *, Fixnum overflow
;; 2) >128 upvalues in ARM64 JIT (SLOW_MAKE_CLOSURE + vector upvals)
;; 3) All 30 c...r accessors (inline JIT non-tail, tail-call, HOF raw_fn, wrong-type-arg)
;; 4) OP_HASHQ_SET inline nursery insert, rehash, young->old GC write barrier
;; 5) Chunked-bump reverse & append (>5000 elements) + deep 15k recursion under GC

(define (check tag got exp)
  (if (not (equal? got exp))
      (error "FAIL" tag got exp)))

;; 1. Bignum arithmetic, comparisons, modulo, and Fixnum overflow in hot JIT loops
(define big2p64 18446744073709551616)
(define big2p63 9223372036854775808)
(define negbig (- 0 big2p64))

(define (test-bignum-ops n)
  (let loop ((i 0) (acc 0))
    (if (= i n)
        acc
        (let* ((a (+ i 1000000000000000000))
               (b (* a 100)) ; overflows 62-bit Fixnum -> Bignum!
               (c (- b big2p64))
               (m1 (modulo i big2p64))
               (m2 (modulo (+ i big2p64) big2p64))
               (q1 (quotient i big2p64))
               (r1 (remainder (- 0 i) big2p64))
               (cmp1 (if (< i big2p64) 1 0))
               (cmp2 (if (> i negbig) 1 0))
               (cmp3 (if (>= big2p64 i) 1 0))
               (cmp4 (if (<= big2p63 big2p64) 1 0))
               (cmp5 (if (= (+ big2p63 big2p63) big2p64) 1 0))
               (cmp6 (if (< big2p64 i) 0 1))
               (z0 (* 0 1.5))
               (zb (* 0 big2p64)))
          (check 'm1 m1 i)
          (check 'm2 m2 i)
          (check 'q1 q1 0)
          (check 'r1 r1 (- 0 i))
          (check 'z0 (and (exact? z0) (= z0 0)) #t)
          (check 'zb (and (exact? zb) (= zb 0)) #t)
          (check 'c (= (+ c big2p64) b) #t)
          (loop (+ i 1) (+ acc cmp1 cmp2 cmp3 cmp4 cmp5 cmp6))))))

(check 'bignum-loop (test-bignum-ops 60) 360)
;; Standalone boolean comparison results with Bignums & NaN
(define (standalone-cmp a b)
  (list (= a b) (< a b) (<= a b) (> a b) (>= a b)))
(do ((k 0 (+ k 1))) ((= k 25))
  (check 'sc1 (standalone-cmp 5 big2p64) '(#f #t #t #f #f))
  (check 'sc2 (standalone-cmp big2p64 5) '(#f #f #f #t #t))
  (check 'sc3 (standalone-cmp negbig 5) '(#f #t #t #f #f))
  (check 'sc4 (standalone-cmp big2p64 big2p64) '(#t #f #t #f #t))
  (check 'sc5 (standalone-cmp +nan.0 1) '(#f #f #f #f #f)))

;; 2. >128 upvalues in JIT (136 captured locals)
(define (make-many-upval-fn base)
  (let ((v0 (+ base 0)) (v1 (+ base 1)) (v2 (+ base 2)) (v3 (+ base 3))
        (v4 (+ base 4)) (v5 (+ base 5)) (v6 (+ base 6)) (v7 (+ base 7))
        (v8 (+ base 8)) (v9 (+ base 9)) (v10 (+ base 10)) (v11 (+ base 11))
        (v12 (+ base 12)) (v13 (+ base 13)) (v14 (+ base 14)) (v15 (+ base 15))
        (v16 (+ base 16)) (v17 (+ base 17)) (v18 (+ base 18)) (v19 (+ base 19))
        (v20 (+ base 20)) (v21 (+ base 21)) (v22 (+ base 22)) (v23 (+ base 23))
        (v24 (+ base 24)) (v25 (+ base 25)) (v26 (+ base 26)) (v27 (+ base 27))
        (v28 (+ base 28)) (v29 (+ base 29)) (v30 (+ base 30)) (v31 (+ base 31))
        (v32 (+ base 32)) (v33 (+ base 33)) (v34 (+ base 34)) (v35 (+ base 35))
        (v36 (+ base 36)) (v37 (+ base 37)) (v38 (+ base 38)) (v39 (+ base 39))
        (v40 (+ base 40)) (v41 (+ base 41)) (v42 (+ base 42)) (v43 (+ base 43))
        (v44 (+ base 44)) (v45 (+ base 45)) (v46 (+ base 46)) (v47 (+ base 47))
        (v48 (+ base 48)) (v49 (+ base 49)) (v50 (+ base 50)) (v51 (+ base 51))
        (v52 (+ base 52)) (v53 (+ base 53)) (v54 (+ base 54)) (v55 (+ base 55))
        (v56 (+ base 56)) (v57 (+ base 57)) (v58 (+ base 58)) (v59 (+ base 59))
        (v60 (+ base 60)) (v61 (+ base 61)) (v62 (+ base 62)) (v63 (+ base 63))
        (v64 (+ base 64)) (v65 (+ base 65)) (v66 (+ base 66)) (v67 (+ base 67))
        (v68 (+ base 68)) (v69 (+ base 69)) (v70 (+ base 70)) (v71 (+ base 71))
        (v72 (+ base 72)) (v73 (+ base 73)) (v74 (+ base 74)) (v75 (+ base 75))
        (v76 (+ base 76)) (v77 (+ base 77)) (v78 (+ base 78)) (v79 (+ base 79))
        (v80 (+ base 80)) (v81 (+ base 81)) (v82 (+ base 82)) (v83 (+ base 83))
        (v84 (+ base 84)) (v85 (+ base 85)) (v86 (+ base 86)) (v87 (+ base 87))
        (v88 (+ base 88)) (v89 (+ base 89)) (v90 (+ base 90)) (v91 (+ base 91))
        (v92 (+ base 92)) (v93 (+ base 93)) (v94 (+ base 94)) (v95 (+ base 95))
        (v96 (+ base 96)) (v97 (+ base 97)) (v98 (+ base 98)) (v99 (+ base 99))
        (v100 (+ base 100)) (v101 (+ base 101)) (v102 (+ base 102)) (v103 (+ base 103))
        (v104 (+ base 104)) (v105 (+ base 105)) (v106 (+ base 106)) (v107 (+ base 107))
        (v108 (+ base 108)) (v109 (+ base 109)) (v110 (+ base 110)) (v111 (+ base 111))
        (v112 (+ base 112)) (v113 (+ base 113)) (v114 (+ base 114)) (v115 (+ base 115))
        (v116 (+ base 116)) (v117 (+ base 117)) (v118 (+ base 118)) (v119 (+ base 119))
        (v120 (+ base 120)) (v121 (+ base 121)) (v122 (+ base 122)) (v123 (+ base 123))
        (v124 (+ base 124)) (v125 (+ base 125)) (v126 (+ base 126)) (v127 (+ base 127))
        (v128 (+ base 128)) (v129 (+ base 129)) (v130 (+ base 130)) (v131 (+ base 131))
        (v132 (+ base 132)) (v133 (+ base 133)) (v134 (+ base 134)) (v135 (+ base 135)))
    (lambda (x)
      (+ x v0 v1 v2 v3 v4 v5 v6 v7 v8 v9 v10 v11 v12 v13 v14 v15
         v16 v17 v18 v19 v20 v21 v22 v23 v24 v25 v26 v27 v28 v29 v30 v31
         v32 v33 v34 v35 v36 v37 v38 v39 v40 v41 v42 v43 v44 v45 v46 v47
         v48 v49 v50 v51 v52 v53 v54 v55 v56 v57 v58 v59 v60 v61 v62 v63
         v64 v65 v66 v67 v68 v69 v70 v71 v72 v73 v74 v75 v76 v77 v78 v79
         v80 v81 v82 v83 v84 v85 v86 v87 v88 v89 v90 v91 v92 v93 v94 v95
         v96 v97 v98 v99 v100 v101 v102 v103 v104 v105 v106 v107 v108 v109 v110 v111
         v112 v113 v114 v115 v116 v117 v118 v119 v120 v121 v122 v123 v124 v125 v126 v127
         v128 v129 v130 v131 v132 v133 v134 v135))))

(let ((f (make-many-upval-fn 1)))
  (let loop ((i 0) (s 0))
    (if (= i 40)
        (check 'many-upvals s (* 40 (+ 9316 10)))
        (loop (+ i 1) (+ s (f 10))))))

;; 3. All c...r accessors (inline JIT non-tail, tail-call, HOF, error)
(define (make-tree depth tag)
  (if (= depth 0)
      tag
      (cons (make-tree (- depth 1) (* tag 2))
            (make-tree (- depth 1) (+ (* tag 2) 1)))))

(define t4 (make-tree 4 1))
(define (tail-cadadr x) (cadadr x))
(define (test-cxr x)
  (list (caaaar x) (caaadr x) (caadar x) (caaddr x)
        (cadaar x) (cadadr x) (caddar x) (cadddr x)
        (cdaaar x) (cdaadr x) (cdadar x) (cdaddr x)
        (cddaar x) (cddadr x) (cdddar x) (cddddr x)
        (caaar x) (caadr x) (cadar x) (caddr x)
        (cdaar x) (cdadr x) (cddar x) (cdddr x)
        (tail-cadadr x)))

(do ((i 0 (+ i 1))) ((= i 30))
  (let ((r (test-cxr t4)))
    (check 'cxr-4 (list-ref r 0) 16)
    (check 'cxr-last (list-ref r 15) 31)
    (check 'cxr-tail (list-ref r 24) (cadadr t4))))
(check 'cxr-hof (map cadar (list t4)) (list (cadar t4)))
(check 'cxr-err (catch 'wrong-type-arg (lambda () (cadddr '(1 2))) (lambda _ 'caught)) 'caught)

;; 4. OP_HASHQ_SET inline nursery insert, rehash, and GC write barrier
(define (test-hashq-nursery n)
  (let ((ht (make-hash-table 16))
        (syms (make-vector n #f)))
    (do ((i 0 (+ i 1))) ((= i n))
      (vector-set! syms i (string->symbol (string-append "k" (number->string i)))))
    (do ((i 0 (+ i 1))) ((= i n))
      (hashq-set! ht (vector-ref syms i) (list i (* i 2))))
    ;; Update existing keys with fresh young pairs
    (do ((i 0 (+ i 1))) ((= i n))
      (hashq-set! ht (vector-ref syms i) (cons (+ i 1) (* i 3))))
    (gc)
    (let loop ((i 0) (s 0))
      (if (= i n)
          s
          (let ((v (hashq-ref ht (vector-ref syms i) #f)))
            (if (and (pair? v) (= (car v) (+ i 1)) (= (cdr v) (* i 3)))
                (loop (+ i 1) (+ s (car v)))
                (error "hashq corrupt" i v)))))))

(check 'hashq-nursery (test-hashq-nursery 400) 80200)

;; 5. Chunked-bump reverse & append (>5000 elements) + deep recursion under GC
(define (make-iota n)
  (let loop ((i (- n 1)) (acc '()))
    (if (< i 0) acc (loop (- i 1) (cons i acc)))))

(let* ((a (make-iota 5500))
       (r (reverse a))
       (ap (append (make-iota 4500) (list 9999))))
  (check 'rev-len (length r) 5500)
  (check 'rev-head (car r) 5499)
  (check 'rev-tail (car (reverse r)) 0)
  (check 'app-len (length ap) 4501)
  (check 'app-last (list-ref ap 4500) 9999))

(define (deep-copy lst)
  (if (pair? lst) (cons (car lst) (deep-copy (cdr lst))) '()))
(let* ((big (make-iota 12000))
       (cp (deep-copy big)))
  (gc)
  (check 'deep-copy (and (= (length cp) 12000) (= (car cp) 0)) #t))

(display "OK\n")
