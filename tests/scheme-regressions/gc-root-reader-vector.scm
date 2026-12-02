;; Latent: read.cpp builds #( ... ) from a heap std::vector<SCM> that the GC
;; cannot see, and Heap::alloc may collect before constructing the VectorObj.
;; Passes today only because conservative scanning finds stale stack slots;
;; meant to fail deterministically under a GC stress mode.
(define src
  (let loop ((i 0) (acc '()))
    (if (= i 400)
        (string-append "#(" (apply string-append acc) ")")
        (loop (+ i 1)
              (cons (string-append "\"s" (number->string i) "\" ("
                                   (number->string i) " . \"t\") 1"
                                   (make-string 25 #\0) " ")
                    acc)))))
(define (check v)
  (let loop ((i 0) (ok #t))
    (if (>= i (vector-length v)) ok
        (loop (+ i 3)
              (and ok (string? (vector-ref v i))
                   (equal? (cdr (vector-ref v (+ i 1))) "t")
                   (= (vector-ref v (+ i 2)) (expt 10 25)))))))
(define (go n bad)
  (if (= n 0) bad
      (let ((v (read (open-input-string src))))
        (make-list 50 (cons n n))
        (go (- n 1) (if (check v) bad (+ bad 1))))))
(write (go 3000 0)) (newline)
