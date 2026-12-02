;; Regression: copy-random-state GC integrity, random:normal-vector! on f64vector,
;; sort/restricted-vector-sort! GC rooting, <= comparator OOB safety, spine mutation,
;; circular list rejection, and uniform vector sorting.
(define (err-key thunk) (catch #t thunk (lambda (k . a) k)))

;; 1. copy-random-state must not sever Heap::head_
(define r-rand-gc
  (let ((v (vector #f)))
    (copy-random-state)
    (gc)
    (vector-set! v 0 (cons 111 222))
    (gc)
    (do ((i 0 (+ i 1))) ((= i 10000)) (cons 999 888))
    (vector-ref v 0)))

;; 2. random:normal-vector! on f64vector
(define r-rand-f64
  (let ((v (make-f64vector 4 0.0)))
    (random:normal-vector! v)
    (f64vector? v)))

;; 3. restricted-vector-sort! GC UAF (N=200 > libc++ stable_sort threshold 128)
(define r-sort-gc
  (let ((v (make-vector 200)))
    (do ((i 0 (+ i 1))) ((= i 200))
      (vector-set! v i (number->string (+ 1000 (- 200 i)))))
    (restricted-vector-sort!
      v
      (lambda (a b)
        (gc)
        (do ((k 0 (+ k 1))) ((= k 200)) (make-string 10 #\X))
        (string<? a b))
      0 200)
    (vector-ref v 105)))

;; 4. sort with non-strict-weak-ordering <= must not read OOB
(define r-sort-le (length (sort (make-list 100 1) <=)))

;; 5. sort! when comparator mutates list spine must not SIGSEGV
(define r-sort-mut
  (let ((x (list 3 2 1)))
    (sort! x (lambda (a b) (set-cdr! x '()) (< a b)))
    #t))

;; 6. circular list & bad args validation
(define r-sort-errs
  (list (symbol? (err-key (lambda ()
                            (let ((c (list 1 2)))
                              (set-cdr! (cdr c) c)
                              (sort c <)))))
        (symbol? (err-key (lambda () (restricted-vector-sort! #(1) 'bad 0 1))))
        (symbol? (err-key (lambda () (sorted? '(1 . 2) <))))
        (symbol? (err-key (lambda () (merge 123 456 <))))
        (equal? (sort (vector 3 1 2) <) #(1 2 3))))

(write (list r-rand-gc r-rand-f64 r-sort-gc r-sort-le r-sort-mut r-sort-errs))
(newline)
