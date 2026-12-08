;; Review Round 26: src/random.cpp & src/sort.cpp NaN/Inf, enclosed-array immutability, pws arity, irritants, GC roots

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr msg margs data)
      (list k subr data))))

;; 1. (random +nan.0) and (random +inf.0) must throw out-of-range
(write (list 'random-nonfinite
             (car (err-info (lambda () (random +nan.0))))
             (car (err-info (lambda () (random +inf.0))))
             (car (err-info (lambda () (random -inf.0))))
             (car (err-info (lambda () (random 0.0))))))
(newline)

;; 2. random:normal-vector!, sort!, stable-sort!, restricted-vector-sort! must reject enclosed arrays
(let ((enc (enclose-array (make-array 0 2 2) 1)))
  (write (list 'enclosed-immutability
               (car (err-info (lambda () (random:normal-vector! enc))))
               (car (err-info (lambda () (sort! enc (lambda (a b) #f)))))
               (car (err-info (lambda () (stable-sort! enc (lambda (a b) #f)))))
               (car (err-info (lambda () (restricted-vector-sort! enc (lambda (a b) #f) 0 2))))
               ;; Guile 1.8.8 also rejects enclosed arrays in non-destructive sort
               (car (err-info (lambda () (sort enc (lambda (a b) #f))))))))
(newline)

;; 3. sort validates 2-arg arity through procedure-with-setter, and restricted-vector-sort! reports exact irritant
(let ((pws1 (make-procedure-with-setter (lambda (x) x) (lambda (x v) v)))
      (v (vector 3 1 2)))
  (write (list 'sort-contracts
               (car (err-info (lambda () (sort '() pws1))))
               (car (err-info (lambda () (sort! '() pws1))))
               (car (err-info (lambda () (merge '() '() pws1))))
               (err-info (lambda () (restricted-vector-sort! v < -1 2)))
               (err-info (lambda () (restricted-vector-sort! v < 0 99)))
               (err-info (lambda () (restricted-vector-sort! v < 2 1))))))
(newline)

;; 4. random-state->datum / datum->random-state / copy-random-state roundtrip under GC pressure
(let* ((rs1 (seed->random-state "r26-seed"))
       (d1 (random-state->datum rs1))
       (rs2 (datum->random-state d1))
       (rs3 (copy-random-state rs1)))
  (write (list 'random-state-roundtrip
               (= (random 1000000 rs1) (random 1000000 rs2))
               (= (random 1000000 rs1) (begin (random 1000000 rs3) (random 1000000 rs3))))))
(newline)
