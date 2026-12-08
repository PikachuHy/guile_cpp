;; Reproduces:
;; 1. Minor GC never tracing BoxObj::val in minor_worklist_ (src/gc.cpp:1875-1900)
;; 2. Minor GC env_cell_upval_links pruning ignoring dead young CompactClosure (src/gc.cpp:1974-1986)
;; 3. Missing generational GC write barriers in hashx-create-handle!, hashx-set!,
;;    hashx-remove!, set-procedure-property!, symbol-fset!, symbol-pset!
;;    (src/hashtab.cpp:436-495; src/properties.cpp:131; src/symbols.cpp:123-132)
;; 4. flush-all-ports iterator invalidation when soft-port flush opens new ports / triggers GC
;;    (src/ports.cpp:419-425)
;; 5. StringBuf UAF across GC compaction in SRFI-13 string-for-each / string-fold / string->list / string-split
;;    (src/srfi13_14.cpp; src/strings.cpp)
;; 6. Unrooted call_args in array-map! / array-for-each when f64vector element alloc triggers GC
;;    (src/eval.cpp:2560, 3868)
;; 7. Unrooted ClosureObj in L_MAKE_CLOSURE when nuv > 8
;;    (src/bytecode.cpp:2873-2895)

(use-modules (srfi srfi-13))

;; 1. Young BoxObj holding young pair across Minor GC
(define box-minor-gc-ok
  (let ((ok #t))
    (define (make-boxed-getter)
      (let ((x #f))
        (let ((g (lambda () x))
              (s (lambda (v) (set! x v))))
          ;; Fill rest of current BumpBlock so (cons 111 222) lands in a fresh young block
          (let pad ((k 0))
            (if (< k 4000) (begin (cons k k) (pad (+ k 1)))))
          (s (cons 111 222))
          g)))
    (let loop ((i 0))
      (if (and ok (< i 120))
          (begin
            (let ((g (make-boxed-getter)))
              ;; Allocate enough young pairs to trigger minor GC while g (and its young BoxObj) is live
              (let alloc ((j 0))
                (if (< j 8000)
                    (begin (cons j j) (alloc (+ j 1)))))
              (let ((v (g)))
                (if (not (and (pair? v) (equal? v '(111 . 222))))
                    (set! ok #f))))
            (loop (+ i 1)))))
    ok))

;; 2. Dead young CompactClosure in env_cell_upval_links recycled into PairObj
(define upval-link-prune-ok
  (let ()
    (define (mk-pair-env)
      (let ((x 1) (y 2))
        (let ((cl (lambda () (+ x y))))
          (procedure-environment cl))))
    (let ((envs '())
          (live-pairs '()))
      (let loop ((i 0))
        (if (< i 200)
            (begin
              (set! envs (cons (mk-pair-env) envs))
              (loop (+ i 1)))))
      ;; Trigger minor GC (freeing dead young CompactClosures) then allocate live pairs into recycled blocks
      (let alloc ((j 0))
        (if (< j 60000)
            (begin
              (set! live-pairs (cons (cons 10 20) live-pairs))
              (alloc (+ j 1)))))
      ;; Mutate y in each saved env; must NOT corrupt live-pairs!
      (for-each (lambda (e) (local-eval '(set! y 99999) e)) envs)
      (let check ((p live-pairs))
        (cond ((null? p) #t)
              ((and (pair? (car p)) (eqv? (caar p) 10) (eqv? (cdar p) 20))
               (check (cdr p)))
              (else #f))))))

;; 3. Generational write barriers on old-gen hashx-*, procedure-property!, symbol-fset!, symbol-pset!
(define write-barriers-ok
  (let ((ht (make-hash-table 16))
        (fn (lambda (x) x))
        (sym (string->symbol "gc-wb-test-sym")))
    ;; Promote ht, fn, sym to old generation
    (gc)
    ;; Store freshly allocated young objects into old objects
    (hashx-create-handle! hash assoc ht (cons 'k1 1) (cons 'v1 10))
    (hashx-set! hash assoc ht (cons 'k2 2) (cons 'v2 20))
    (set-procedure-property! fn 'prop (cons 'p 30))
    (symbol-fset! sym (cons 'f 40))
    (symbol-pset! sym (cons 'p 50))
    ;; Churn nursery to trigger minor GCs
    (let loop ((i 0))
      (if (< i 200000)
          (begin
            (cons i i)
            (loop (+ i 1)))))
    (let ((ok (and (equal? (hashx-ref hash assoc ht '(k1 . 1)) '(v1 . 10))
                   (equal? (hashx-ref hash assoc ht '(k2 . 2)) '(v2 . 20))
                   (equal? (procedure-property fn 'prop) '(p . 30))
                   (equal? (symbol-fref sym) '(f . 40))
                   (equal? (symbol-pref sym) '(p . 50)))))
      (hashx-remove! hash assoc ht '(k1 . 1))
      (and ok (not (hashx-ref hash assoc ht '(k1 . 1)))))))

;; 4. flush-all-ports with soft-port callback opening ports & triggering GC
(define flush-all-ports-ok
  (let ((flushed 0)
        (extras '()))
    (let ((sp (make-soft-port
               (vector
                (lambda (c) #t)
                (lambda (s) #t)
                (lambda ()
                  (set! flushed (+ flushed 1))
                  (if (= flushed 1)
                      (begin
                        (let loop ((i 0))
                          (if (< i 40)
                              (begin
                                (set! extras (cons (open-output-string) extras))
                                (loop (+ i 1)))))
                        (gc))))
                #f
                #f)
               "w")))
      (display "x" sp)
      (flush-all-ports)
      (for-each close-port extras)
      (close-port sp)
      (= flushed 0))))

;; 5. StringBuf pinning across GC compaction in SRFI-13 string-for-each & string-fold
(define stringbuf-pin-ok
  (let ((s (make-string 32 #\a))
        (junk '())
        (seen '()))
    (let loop ((i 0))
      (if (< i 2000)
          (begin
            (set! junk (cons (make-string 32 #\Z) junk))
            (loop (+ i 1)))))
    (set! junk #f)
    (string-for-each
     (lambda (ch)
       (set! seen (cons ch seen))
       (if (= (length seen) 1)
           (begin
             (gc)
             (let fill ((k 0))
               (if (< k 4000)
                   (begin
                     (make-string 32 #\Z)
                     (fill (+ k 1))))))))
     s)
    (string=? (list->string (reverse seen)) s)))

;; 6. array-map! / array-for-each rooting call_args across f64vector GC allocations
(define array-map-rooting-ok
  (let* ((n 128)
         (a1 (make-f64vector n 1.5))
         (a2 (make-f64vector n 2.5))
         (a3 (make-f64vector n 3.5))
         (dst (make-vector n 0.0)))
    (let loop ((r 0))
      (if (< r 40)
          (begin
            (array-map! dst (lambda (x y z) (+ x y z)) a1 a2 a3)
            (loop (+ r 1)))))
    (let check ((i 0))
      (cond ((= i n) #t)
            ((= (vector-ref dst i) 7.5) (check (+ i 1)))
            (else #f)))))

;; 7. L_MAKE_CLOSURE with nuv > 8 under GC pressure
(define big-closure-root-ok
  (let ((make-big
         (lambda (a b c d e f g h i j)
           (lambda () (+ a b c d e f g h i j)))))
    (let loop ((k 0) (ok #t))
      (if (or (not ok) (= k 5000))
          ok
          (let ((fn (make-big 1 2 3 4 5 6 7 8 9 10)))
            (loop (+ k 1) (= (fn) 55)))))))

(write (list box-minor-gc-ok
             upval-link-prune-ok
             write-barriers-ok
             flush-all-ports-ok
             stringbuf-pin-ok
             array-map-rooting-ok
             big-closure-root-ok))
(newline)
