;; Review Round 27: src/arrays.cpp uniform-vector & bitvector contracts, atomic bit-set*!, GC roots

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) '(ok))
    (lambda (k subr msg margs data)
      (list k subr data))))

;; 1. Zero-length make-<T>vector & make-typed-array must still validate fill value
(write (list 'zero-len-fill-check
             (car (err-info (lambda () (make-u8vector 0 'bogus))))
             (car (err-info (lambda () (make-u8vector 0 999))))
             (car (err-info (lambda () (make-s8vector 0 -200))))
             (car (err-info (lambda () (make-f64vector 0 'bogus))))
             (car (err-info (lambda () (make-c64vector 0 'bogus))))
             (car (err-info (lambda () (make-typed-array 'u8 'bogus 0))))
             (car (err-info (lambda () (make-typed-array 'u16 70000 '(0 -1)))) )))
(newline)

;; 2. bit-set*! with u32vector must be atomic when an index is out of range
(let ((bv (bitvector #f #f #f #f)))
  (let ((err (car (err-info (lambda () (bit-set*! bv #u32(0 2 99) #t))))))
    (write (list 'bit-set-atomic err (bitvector->list bv)))))
(newline)

;; 3. f64vector->list / c64vector->list / u64vector->list / bitvector->list under GC pressure
(let* ((fv (make-f64vector 24 3.25))
       (cv (make-c64vector 16 1.5+2.5i))
       (uv (make-u64vector 16 #xffffffffffffffff))
       (bv (bitvector #t #f #t #t #f #t #f #f #t #t #f #t)))
  (write (list 'list-conversions
               (length (f64vector->list fv))
               (= (car (f64vector->list fv)) 3.25)
               (length (c64vector->list cv))
               (= (car (c64vector->list cv)) 1.5+2.5i)
               (length (u64vector->list uv))
               (= (car (u64vector->list uv)) #xffffffffffffffff)
               (bitvector->list bv))))
(newline)

;; 4. read_uniform_vector_body / list->u8vector error subr & u8vector fill broadcast
(write (list 'uvec-fill-and-subr
             (u8vector->list (make-u8vector 4 42))
             (c64vector->list (make-c64vector 2 2.0-3.0i))
             (car (err-info (lambda () (list->u8vector '(1 2 . 3)))))
             (car (err-info (lambda () (list->u8vector '(1 300)))))))
(newline)
