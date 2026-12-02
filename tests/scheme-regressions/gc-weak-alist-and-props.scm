;; Regression: weak-alist-vector non-pair & improper-tail GC UAF,
;; set-procedure-properties! ProcWithSetter SIGSEGV, set-source-property! persistence,
;; make-string/make-vector huge allocation catchability, and 1D shared array vector ops.
(use-modules (ice-9 weak-vector))
(define (err-key thunk) (catch #t thunk (lambda (k . a) k)))

;; 1. weak-key-alist-vector non-pair slot and improper pair tail must survive GC
(define r-walist
  (let ((wv (make-weak-key-alist-vector 4)))
    (vector-set! wv 0 (string-copy "alive-non-pair"))
    (vector-set! wv 1 (cons (cons 1 2) (string-copy "alive-tail")))
    (gc)
    (do ((i 0 (+ i 1))) ((= i 3000)) (string-copy "OVERWRITTEN!!!"))
    (list (vector-ref wv 0) (cdr (vector-ref wv 1)))))

;; 2. set-procedure-properties! on procedure-with-setter must not SIGSEGV
(define r-pws-props
  (let ((p (make-procedure-with-setter car set-car!)))
    (symbol? (err-key (lambda ()
                        (set-procedure-properties! p #f)
                        (procedure-properties p))))))

;; 3. set-source-property! on reader-annotated pair must persist
(define r-src-prop
  (begin
    (read-enable 'positions)
    (let ((x (with-input-from-string "(a b)" read)))
      (set-source-property! x 'line 999)
      (source-property x 'line))))

;; 4. huge make-string / make-vector & signed overflow in vector-move-right! / substring-move!
(define r-alloc-ovf
  (list (symbol? (err-key (lambda () (make-string (expt 2 60)))))
        (symbol? (err-key (lambda () (make-vector (expt 2 60)))))
        (symbol? (err-key (lambda () (vector-move-right! #(1 2) -1 (- (ash 1 63) 1) #(3 4) 0))))
        (symbol? (err-key (lambda () (substring-move! "abc" 0 3 (string-copy "def") (- (ash 1 63) 1)))))))

;; 5. 1D zero-based shared array over vector works with vector-ref/length/set!
(define r-vec-shared
  (let* ((v (vector 10 20 30 40))
         (b (make-shared-array v (lambda (i) (list (+ i 1))) 2)))
    (vector-set! b 1 99)
    (list (vector-length b) (vector-ref b 0) (vector-ref v 2))))

(write (list r-walist r-pws-props r-src-prop r-alloc-ovf r-vec-shared))
(newline)
