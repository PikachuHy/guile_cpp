;; Review Round 28: cyclic array equal?, overlapping array-copy!, empty/ro array-fill!, exact subr/pos

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) '(ok))
    (lambda (k subr msg margs data)
      (list k subr data))))

;; 1. Exact subr name & arg position on non-array errors (must NOT say "array")
(write (list 'exact-subrs
             (cadr (err-info (lambda () (array-dimensions 42))))
             (cadr (err-info (lambda () (array-ref 42 0))))
             (cadr (err-info (lambda () (array-set! 42 1 0))))
             (cadr (err-info (lambda () (array->list 42))))
             (cadr (err-info (lambda () (array-fill! 42 0))))
             (cadr (err-info (lambda () (array-copy! #(1) 42))))
             (cadr (err-info (lambda () (make-shared-array 42 list 1))))
             (cadr (err-info (lambda () (transpose-array 42 0))))
             (cadr (err-info (lambda () (enclose-array 42 0))))))
(newline)

;; 2. Empty typed / read-only array-fill! must validate element type and mutability
(write (list 'empty-fill-validation
             (car (err-info (lambda () (array-fill! (make-u8vector 0) 'bogus))))
             (car (err-info (lambda () (array-fill! (make-u8vector 0) 999))))
             (car (err-info (lambda () (array-fill! (make-bitvector 0) 'bogus))))
             (car (err-info (lambda () (array-fill! (make-string 0) 123))))
             (car (err-info (lambda () (array-fill! (substring/read-only (string-copy "abc") 0 0) #\a))))))
(newline)

;; 3. Overlapping aliased array-copy! must preserve source values
(let* ((v (vector 1 2 3 4 5))
       (src (make-shared-array v (lambda (i) (list i)) 4))
       (dst (make-shared-array v (lambda (i) (list (+ i 1))) 4)))
  (array-copy! src dst)
  (write (list 'overlap-copy (vector->list v))))
(newline)

;; 4. Cyclic 2x2 arrays & cyclic structs must terminate quickly in equal? / array-equal?
(let ((a1 (make-array #f 2 2))
      (a2 (make-array #f 2 2))
      (a3 (make-array #f 2 2)))
  (array-fill! a1 a1)
  (array-fill! a2 a2)
  (array-fill! a3 a3)
  (array-set! a3 'diff 1 1)
  (write (list 'cyclic-array-equal
               (equal? a1 a2)
               (array-equal? a1 a2)
               (equal? a1 a3)
               (array-equal? a1 a3))))
(newline)

;; 5. Uniform-vector array-equal? under GC pressure
(let ((u1 (make-f64vector 16 2.5))
      (u2 (make-f64vector 16 2.5))
      (u3 (make-f64vector 16 3.5)))
  (write (list 'uvec-array-equal
               (equal? u1 u2)
               (array-equal? u1 u2)
               (equal? u1 u3))))
(newline)
