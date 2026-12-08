;; Regression: Oracle-discovered contracts
;; 1. Real * Complex and Complex / Real with infinities (no spurious 0.0*inf=NaN)
;; 2. Real / Complex signed-zero preservation across all quadrants (Smith scaling)
;; 3. list-head / list-tail / list-cdr-ref throw wrong-type-arg on short/improper list
;;    and out-of-range on negative index (and list-head is GC_ZEAL-safe)
;; 4. make-soft-port write-char invokes string-writer v[1] when provided (matching Guile 1.8.8)

(define (fmt-num x)
  (cond
    ((and (real? x) (inexact? x) (not (= x x))) 'nan)
    ((and (real? x) (inexact? x) (eqv? x -0.0)) '-0.0)
    ((and (real? x) (inexact? x) (eqv? x 0.0)) '0.0)
    ((and (complex? x) (not (real? x)))
     (list 'c (fmt-num (real-part x)) (fmt-num (imag-part x))))
    (else x)))

;; 1 & 2. Complex/real mul & div
(write (map fmt-num
            (list (* 0.0 +inf.0+3i)
                  (* 2.0 +inf.0+1i)
                  (* 2.0 1+inf.0i)
                  (* +inf.0 1+2i)
                  (/ +inf.0+2i 2.0)
                  (/ 2.0+inf.0i 2.0)
                  (/ -0.0 1+2i)
                  (/ -0.0 1-2i)
                  (/ -0.0 -1+2i)
                  (/ -0.0 -1-2i)
                  (/ -0.0 0+1i)
                  (/ 0.0 -1+2i))))
(newline)

;; 3. list-head / list-tail / list-cdr-ref error keys + normal GC-heavy list-head
(define (err-key thunk)
  (catch #t (lambda () (list 'ok (thunk))) (lambda (k . a) (list 'err k))))

(write (list (err-key (lambda () (list-head '(1 2) 5)))
             (err-key (lambda () (list-head '(1 2) -1)))
             (err-key (lambda () (list-head '(1 . 2) 2)))
             (err-key (lambda () (list-tail '(1 2) 5)))
             (err-key (lambda () (list-tail '(1 2) -1)))
             (err-key (lambda () (list-cdr-ref '(1 2) 5)))
             (err-key (lambda () (list-cdr-ref '(1 2) -1)))
             (list-head '(a b c d e f g h) 5)))
(newline)

;; 4. Soft port write-char invokes v[1] when non-#f
(let* ((log '())
       (sp (make-soft-port
             (vector (lambda (c) (set! log (cons (list 'ch c) log)))
                     (lambda (s) (set! log (cons (list 'str s) log)))
                     (lambda () (set! log (cons 'flush log)))
                     #f
                     (lambda () (set! log (cons 'close log))))
             "w")))
  (write-char #\a sp)
  (display "bc" sp)
  (write-char #\d sp)
  (force-output sp)
  (close-port sp)
  (write (reverse log))
  (newline))
