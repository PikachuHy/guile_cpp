;; Comprehensive regression for compiler/LSP VM fast ops & ARM64 JIT inline paths:
;; string/char/bitwise/division/pair/struct/SRFI-9/hash/list/display/upvals>8/global-set/rebind.
(use-modules (srfi srfi-9))

;; 1. String & char ops + GC string compaction safety
(define (scan-str s)
  (let ((n (string-length s)))
    (let loop ((i 0) (sum 0))
      (if (= i n)
          sum
          (let ((c (string-ref s i)))
            (loop (+ i 1)
                  (+ sum (char->integer c)
                     (if (char=? c (integer->char 97)) 100 0))))))))

(define str-res
  (let ((s (string-copy "abracadabra")))
    (let loop ((k 0) (last 0))
      (if (= k 35)
          last
          (begin
            (if (= k 25) (gc))
            (loop (+ k 1) (scan-str s)))))))

(define str-eq-res
  (let ((f (lambda (a b) (string=? a b))))
    (do ((i 0 (+ i 1))) ((= i 35)) (f "abc" "abc"))
    (list (f "abc" "abc")
          (f "abc" "abd")
          (f "abc" "xbc")
          (f "abc" "ab")
          (f "" "")
          (catch #t (lambda () (f "a" 1)) (lambda (k . a) k)))))

;; 2. Bitwise & integer division ops (fixnum + negative + bignum overflow + div-by-zero)
(define (bit-and-div a b s)
  (list (logand a b)
        (logior a b)
        (logxor a b)
        (lognot a)
        (ash a s)
        (quotient a b)
        (remainder a b)
        (modulo a b)))

(do ((i 0 (+ i 1))) ((= i 35)) (bit-and-div 123 7 3))
(define bit-div-res
  (list (bit-and-div -17 5 -2)
        (bit-and-div 17 -5 4)
        (bit-and-div 1 2 62) ;; ash overflow to bignum!
        (catch #t (lambda () (bit-and-div 10 0 1)) (lambda (k . a) k))))

;; 3. Pair accessors/mutators + young-gen write barrier + memq/assq edge cases
(define (pair-ops-test xs)
  (list (cadr xs) (caddr xs) (cadddr xs) (cddr xs) (caar (list xs)) (cdar (list xs))))

(do ((i 0 (+ i 1))) ((= i 35)) (pair-ops-test '(1 2 3 4 5)))
(define pair-res
  (let ((cell (cons 'old-a 'old-d)))
    (gc) ;; tenure cell to old generation
    (let ((setter (lambda (p i)
                    (set-car! p (cons 'young-car i))
                    (set-cdr! p (cons 'young-cdr i)))))
      (do ((i 0 (+ i 1))) ((= i 35)) (setter cell i))
      (gc) ;; minor GC verifies write barrier kept young pairs alive!
      (list (pair-ops-test '(10 20 30 40 50))
            (car cell)
            (cdr cell)))))

(define memq-assq-res
  (let ((f-memq (lambda (k xs) (memq k xs)))
        (f-assq (lambda (k al) (assq k al))))
    (do ((i 0 (+ i 1))) ((= i 35))
      (f-memq 'b '(a b c))
      (f-assq 'b '((a . 1) (b . 2))))
    (let ((long-list (let lp ((i 0) (acc '())) (if (= i 80) acc (lp (+ i 1) (cons i acc)))))
          (cyc (list (cons 'x 1))))
      (set-cdr! cyc cyc)
      (list (f-memq 'c '(a b c))
            (f-memq 'a '(a b c))
            (f-memq 'z '(a b c))
            (catch #t (lambda () (f-memq 'a '(a . b))) (lambda (k . a) k))
            (pair? (f-memq 0 long-list))
            (f-assq 'b '((a . 1) (b . 2) (c . 3)))
            (f-assq 'z '((a . 1) (b . 2)))
            (catch #t (lambda () (f-assq 'y cyc)) (lambda (k . a) k))))))

;; 4. SRFI-9 record accessors/modifiers + uncommon-trap type error
(define-record-type <box2>
  (make-box2 a b)
  box2?
  (a box2-a set-box2-a!)
  (b box2-b set-box2-b!))

(define srfi9-res
  (let ((b (make-box2 1 2)))
    (gc) ;; tenure record to old gen
    (let ((step (lambda (r i)
                  (set-box2-a! r (+ (box2-a r) i))
                  (set-box2-b! r (cons i (box2-b r))))))
      (do ((i 0 (+ i 1))) ((= i 40)) (step b i))
      (gc)
      (list (box2-a b)
            (car (box2-b b))
            (catch #t (lambda () (box2-a 42)) (lambda (k . a) k))
            (catch #t (lambda () (set-box2-a! 42 1)) (lambda (k . a) k))))))

;; 5. Hash tables: initial size 31 + rehash to pow2 (64/128) + young-gen value update + shared string array
(define hash-res
  (let ((ht31 (make-hash-table 3))
        (htbig (make-hash-table 64))
        (hstr (make-hash-table 31))
        (update-hq (lambda (h k v) (hashq-set! h k v) (hashq-ref h k 'miss))))
    (do ((i 0 (+ i 1))) ((= i 40))
      (update-hq ht31 (string->symbol (string-append "k" (number->string (modulo i 10)))) (cons i 'v))
      (update-hq htbig (string->symbol (string-append "b" (number->string i))) (cons i 'big)))
    (gc)
    ;; Update existing key in old-gen table with freshly consed young value, then minor GC!
    (let ((k0 (string->symbol "k0")))
      (update-hq ht31 k0 (cons 'fresh-young 99))
      (gc)
      (let ((sa (make-shared-array "abcdef" (lambda (i) (list (+ i 1))) 3)))
        (hash-set! hstr sa 'shared-ok)
        (list (hashq-ref ht31 k0)
              (hashq-ref ht31 'absent 'def)
              (hashq-ref htbig (string->symbol "b39"))
              (hash-ref hstr "bcd"))))))

;; 6. StringPort display/write-char/newline + port-line/column + SoftPort fallback
(define port-res
  (let ((emit (lambda (p i)
                (display "x=" p)
                (display i p)
                (write-char #\tab p)
                (display 'ok p)
                (display #t p)
                (display #f p)
                (display '() p)
                (newline p))))
    (let* ((s (call-with-output-string
                (lambda (p)
                  (do ((i -2 (+ i 1))) ((= i 38)) (emit p i)))))
           (pos (let ((p (open-output-string)))
                  (emit p -5)
                  (list (port-line p) (port-column p))))
           (soft-log '())
           (sp (make-soft-port
                 (vector (lambda (c) (set! soft-log (cons c soft-log)))
                         (lambda (s) (set! soft-log (cons s soft-log)))
                         (lambda () #t)
                         #f
                         (lambda () #t))
                 "w")))
      (emit sp 7)
      (list (string-length s)
            pos
            (pair? soft-log)))))

;; 7. Inline SubrDirect list / length / list-ref + >8 upvals + OP_GLOBAL_SET
(define *g-counter* 0)
(define (test-upvals-and-gset)
  (let ((u0 1) (u1 2) (u2 3) (u3 4) (u4 5) (u5 6)
        (u6 7) (u7 8) (u8 9) (u9 10) (u10 11) (u11 12))
    (let ((inner (lambda (n)
                   (let lp ((i 0) (acc 0))
                     (if (= i n)
                         acc
                         (let* ((xs (list u0 u1 u2 u11))
                                (v (+ (length xs) (list-ref xs 3) u8 u9 u10)))
                           (set! *g-counter* (+ *g-counter* 1))
                           (lp (+ i 1) (+ acc v u3 u4 u5 u6 u7))))))))
      (inner 40))))

(define upv-gset-res
  (let ((ans (test-upvals-and-gset)))
    (list ans *g-counter*)))

;; 8. vector? on 1D shared array in JIT
(define (check-vecp x) (vector? x))
(do ((i 0 (+ i 1))) ((= i 35)) (check-vecp #(1 2)))
(define vecp-res
  (list (check-vecp #(1 2))
        (check-vecp (make-shared-array #(10 20 30) list 2))
        (check-vecp "abc")))

(write (list str-res str-eq-res bit-div-res pair-res memq-assq-res srfi9-res hash-res port-res upv-gset-res vecp-res))
(newline)
