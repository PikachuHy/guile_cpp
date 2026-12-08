;; Review Round 31: src/print.cpp huge array streaming, newline error subr, truncated-print kwargs, GC roots

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr msg margs data)
      (list k subr data))))

;; 1. Printing huge empty-outer / 0-stride arrays must NOT throw out-of-range from array->list
(let* ((a1 (make-array 0 '(0 200000000) '(0 -1) 2))
       (a2 (make-shared-array (vector 1) (lambda (i) '(0)) 100000000))
       (s1 (call-with-output-string (lambda (p) (truncated-print a1 #:port p #:width 30))))
       (s2 (call-with-output-string (lambda (p) (truncated-print a2 #:port p #:width 20)))))
  (write (list 'huge-array-print
               (string? s1) (> (string-length s1) 0) (<= (string-length s1) 30)
               (string? s2) (> (string-length s2) 0) (<= (string-length s2) 20)
               (object->string (make-array 42))
               (object->string (make-array 0 2 0 3)))))
(newline)

;; 2. newline on input port or closed output port must report subr "newline"
(let ((in (open-input-string "abc"))
      (out (open-output-string)))
  (close-output-port out)
  (let ((e1 (err-info (lambda () (newline in))))
        (e2 (err-info (lambda () (newline out)))))
    (write (list 'newline-errors
                 (list (car e1) (cadr e1))
                 (list (car e2) (cadr e2))))))
(newline)

;; 3. truncated-print must reject non-keyword / unknown keyword arguments
(write (list 'trunc-kwargs
             (car (err-info (lambda () (truncated-print 1 'not-a-kw 2))))
             (car (err-info (lambda () (truncated-print 1 #:unknown-opt 2))))))
(newline)

;; 4. object->string / write of boxed uniform vectors & arrays under GC pressure
(let ((uv (make-f64vector 24 1.5))
      (ar (make-typed-array 'f64 2.5 3 4)))
  (write (list 'print-gc-roots
               (string? (object->string uv))
               (string? (object->string ar))
               (car (err-info (lambda () (object->string 1 'not-proc)))))))
(newline)
