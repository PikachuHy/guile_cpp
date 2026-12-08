;; Reproduces:
;; 1. expt / integer-expt subnormal underflow on negative exponents (src/numbers.cpp:1737-1745)
;; 2. (rationalize +inf.0 +inf.0) -> out-of-range (src/numbers.cpp:1939-1942)
;; 3. array-map! & array-for-each on 1D shifted equal-length bounds and 2D rejection (src/eval.cpp:2494-2501)
;; 4. 1D zero-based shared uniform arrays & restricted-vector-sort! (src/arrays.cpp:339-457; src/eval.cpp:2299)
;; 5. make-typed-array bad fill, make-shared-array bad mapfunc, enclose-array, bit-set*!, bit-count* (src/arrays.cpp)
;; 6. SRFI-1/13/14 validation: drop-right! k>0 improper, iota/list-tabulate neg, string-reverse bounds, char-set-hash neg
;; 7. Reader delimiter char literals (#\ a, #\(a) (src/read.cpp:210-229)
;; 8. Keyword #{...}# escaping & print-options quote-keywordish-symbols (src/print.cpp:115-149)
;; 9. Array reader & printer immune to local shadowing of list->typed-array / array->list (src/read.cpp, src/print.cpp)
;; 10. debug-options atomic rollback & unknown option rejection in read-options/debug-options (src/options.cpp)

(use-modules (srfi srfi-1) (srfi srfi-13) (srfi srfi-14))

(define (catch-err thunk)
  (catch #t (lambda () (thunk) 'no-err) (lambda (k . a) k)))

;; 1. expt & integer-expt subnormal precision
(define expt-subnormal-ok
  (and (> (expt 2.0 -1024) 0.0)
       (> (expt 2.0 -1074) 0.0)
       (> (integer-expt 2.0 -1024) 0.0)
       (= (* (expt 2.0 -1024) (expt 2.0 1020)) 0.0625)))

;; 2. rationalize +inf.0 +inf.0
(define rat-inf-err (catch-err (lambda () (rationalize +inf.0 +inf.0))))

;; 3. array-map! & array-for-each 1D shifted bounds allowed, 2D shifted rejected
(define array-map-bounds-res
  (let ((a1 (make-array 0 '(1 3)))
        (b1 (make-array 5 '(10 12)))
        (sum 0)
        (a2 (make-array 0 '(1 2) 1))
        (b2 (make-array 5 '(7 8) 1)))
    (array-map! a1 (lambda (x) (+ x 1)) b1)
    (array-for-each (lambda (x y) (set! sum (+ sum x y))) a1 b1)
    (list (array->list a1)
          sum
          (catch-err (lambda () (array-map! a2 (lambda (x) x) b2))))))

;; 4. 1D zero-based shared uniform arrays & restricted-vector-sort!
(define shared-uniform-and-sort-res
  (let* ((a (make-typed-array 'u8 5 4))
         (s (make-shared-array a (lambda (i) (list i)) 3))
         (v (vector 3 1 2 9))
         (sv (make-shared-array v (lambda (i) (list i)) 3)))
    (restricted-vector-sort! sv < 0 3)
    (list (uniform-vector? s) (u8vector? s) (u8vector-ref s 0) v)))

;; 5. make-typed-array bad fill, make-shared-array bad mapfunc, enclose-array, bit-set*!, bit-count*
(define array-extras-res
  (let ((bv (bitvector #f #f #f #f #f)))
    (bit-set*! bv #u32(1 3) #t)
    (list (catch-err (lambda () (make-typed-array 'a 42 3)))
          (catch-err (lambda () (make-shared-array #(1 2 3) 42 0)))
          (array->list (enclose-array #2((1 2 3) (4 5 6)) 0))
          (bitvector->list bv)
          (bit-count* bv #*11100 #t)
          (bit-count* bv #u32(0 1 3) #t))))

;; 6. SRFI-1 / SRFI-13 / SRFI-14 validation
(define srfi-validation-res
  (list (catch-err (lambda () (drop-right! (cons* 1 2 3 'd) 1)))
        (catch-err (lambda () (iota -1)))
        (catch-err (lambda () (list-tabulate -1 (lambda (x) x))))
        (catch-err (lambda () (string-reverse "abc" 2 1)))
        (catch-err (lambda () (char-set-hash char-set:ascii -5)))))

;; 7. Reader delimiter char literals
(define reader-delim-chars
  (list (call-with-input-string "#\\ a" (lambda (p) (list (read p) (read p))))
        (call-with-input-string "#\\(a" (lambda (p) (list (read p) (read p))))))

;; 8. Keyword escaping & quote-keywordish-symbols
(define kw-print-res
  (let* ((k (symbol->keyword (string->symbol "a b")))
         (s (object->string k))
         (rt (call-with-input-string s read)))
    (read-set! keywords 'prefix)
    (let ((sym-str (object->string (string->symbol ":foo"))))
      (read-set! keywords #f)
      (list (eq? k rt) sym-str))))

;; 9. Array reader & printer immune to local module shadowing
(define array-shadow-res
  (let ((m (make-module)))
    (module-use! m (resolve-interface '(guile)))
    (eval '(begin
             (define list->typed-array 42)
             (define array->list 42)
             (list (call-with-input-string "#2((1 2) (3 4))" read)
                   (object->string (make-array 1 2 2))))
          m)))

;; 10. debug-options rollback & unknown options rejection
(define options-res
  (let ((before (debug-options)))
    (let ((e1 (catch-err (lambda () (debug-options '(backtrace bogus-option)))))
          (e2 (catch-err (lambda () (read-options '(no-such-option))))))
      (list e1 e2 (equal? before (debug-options))))))

(write (list expt-subnormal-ok
             rat-inf-err
             array-map-bounds-res
             shared-uniform-and-sort-res
             array-extras-res
             srfi-validation-res
             reader-delim-chars
             kw-print-res
             array-shadow-res
             options-res))
(newline)
