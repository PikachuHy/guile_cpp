;; Review R110: (setter <primitive>) rebind/pure-module safety, missing standard setters,
;; and procedure-environment / start-stack GC rooting safety under GC_ZEAL+GC_VERIFY.

(define (err-key thunk)
  (catch #t thunk (lambda (k . a) k)))

;; 1. (setter car) must not be corrupted when `set-car!` is rebound in user module
(define orig-set-car! set-car!)
(set! set-car! 999)
(define s-car-rebound (setter car))
(set! set-car! orig-set-car!)
(define r-rebound (eq? s-car-rebound orig-set-car!))

;; 2. (setter car) must work inside a #:pure module where `set-car!` is unbound
(define pure-mod (make-module 7 '()))
(define r-pure-setter
  (let ((saved (current-module)))
    (dynamic-wind
      (lambda () (set-current-module pure-mod))
      (lambda () (eq? (setter car) orig-set-car!))
      (lambda () (set-current-module saved)))))

;; 3. Standard Guile 1.8.8 primitive setters (hash-ref, hashq-ref, hashv-ref,
;;    procedure-property, object-property, source-property, port-line, port-column)
(define ht (make-hash-table 7))
(define r-hash-set
  (catch #t
    (lambda ()
      (set! (hash-ref ht "k") 10)
      (set! (hashq-ref ht 'q) 20)
      (set! (hashv-ref ht 3) 30)
      (list (hash-ref ht "k") (hashq-ref ht 'q) (hashv-ref ht 3)))
    (lambda (k . a) (list 'err k))))

(define p (open-input-string "hello"))
(define r-port-set
  (catch #t
    (lambda ()
      (set! (port-line p) 7)
      (set! (port-column p) 12)
      (list (port-line p) (port-column p)))
    (lambda (k . a) (list 'err k))))

(define (dummy-fn x) x)
(define r-prop-set
  (catch #t
    (lambda ()
      (set! (procedure-property dummy-fn 'tag) 'ok-prop)
      (procedure-property dummy-fn 'tag))
    (lambda (k . a) (list 'err k))))

;; 4. Non-setter primitive still throws wrong-type-arg
(define r-bad-setter (err-key (lambda () (setter +))))

;; 5. procedure-environment with CellCar/CellCdr upvalues + start-stack under GC
(define r-env-gc
  (let ((x 10) (y 20))
    (let ((e (procedure-environment (lambda () (+ x y)))))
      (let loop ((i 0) (acc 0))
        (if (< i 80)
            (let* ((f (local-eval '(lambda () (+ x y)) e))
                   (e2 (procedure-environment f))
                   (v (start-stack 'r110-stk (local-eval '(+ x y) e2))))
              (loop (+ i 1) (+ acc v)))
            (= acc (* 80 30)))))))

(write (list r-rebound r-pure-setter r-hash-set r-port-set r-prop-set r-bad-setter r-env-gc))
(newline)
