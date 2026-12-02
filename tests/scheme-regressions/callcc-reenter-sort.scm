;; Re-entering a continuation captured inside a C++ callback (sort's
;; comparator) after the callback returned must resume inside sort.
;; The bug silently skips the rest of the program with exit status 0.
(define (run)
  (let ((k #f) (n 0))
    (let ((r (sort (list 3 1 2)
                   (lambda (a b)
                     (if (not k) (call/cc (lambda (c) (set! k c))))
                     (< a b)))))
      (set! n (+ n 1))
      (if (< n 3) (k #t))
      (list n r))))
(write (run)) (newline)
(write 'end) (newline)
