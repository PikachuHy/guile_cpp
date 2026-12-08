;; Round 101: gc-live-object-stats must report all SlabPool & BumpArena live types
;; (string, symbol, vector, struct, hashtable, bignum, etc.) with GC-safe rooting,
;; and issue-deprecation-warning / add-feature! must be GC-root-safe.

(use-modules (srfi srfi-9))
(define-record-type <r101-pt> (make-r101-pt x y) r101-pt? (x r101-x) (y r101-y))

(define live-str (string-copy "r101-live-string"))
(define live-vec (vector 1 2 3 4))
(define live-ht (make-hash-table 16))
(define live-rec (make-r101-pt 10 20))
(define live-big (+ (ash 1 100) 7))

(define stats (gc-live-object-stats))
(define (stat-count name)
  (let ((p (assoc name stats)))
    (and p (integer? (cdr p)) (> (cdr p) 0))))

;; Verify creating additional CompactStructs increases "struct" count
(define struct-before (let ((p (assoc "struct" stats))) (if p (cdr p) 0)))
(define extra-recs (let lp ((i 0) (acc '()))
                     (if (< i 50) (lp (+ i 1) (cons (make-r101-pt i (+ i 1)) acc)) acc)))
(define stats2 (gc-live-object-stats))
(define struct-after (let ((p (assoc "struct" stats2))) (if p (cdr p) 0)))

;; Verify issue-deprecation-warning works safely with a soft port triggering GC
(define dep-buf "")
(define dep-sp
  (make-soft-port
   (vector (lambda (c) (set! dep-buf (string-append dep-buf (string c))))
           (lambda (s) (gc) (set! dep-buf (string-append dep-buf s)))
           (lambda () #t)
           #f
           (lambda () #t))
   "w"))
(define prev-err (current-error-port))
(set-current-error-port dep-sp)
(issue-deprecation-warning "dep-" 101 " test")
(set-current-error-port prev-err)

;; Verify add-feature! works cleanly
(add-feature! 'r101-test-feature)
(define feat-ok (and (memq 'r101-test-feature *features*) #t))

(write (list (stat-count "string")
             (stat-count "symbol")
             (stat-count "vector")
             (stat-count "struct")
             (stat-count "hashtable")
             (stat-count "pair")
             (stat-count "closure")
             (>= (- struct-after struct-before) 50)
             (and (pair? extra-recs) (string? live-str) (vector? live-vec)
                  (hash-table? live-ht) (r101-pt? live-rec) (exact? live-big))
             dep-buf
             feat-ok))
(newline)
