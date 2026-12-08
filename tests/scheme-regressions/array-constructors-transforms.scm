;; Review Round 29: make-array/list->array subrs, transpose-array irritant, enclose-array zero-dim,
;; make-shared-array int128 overflow guard, empty read-only array-map!/array-index-map!, GC roots

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr msg margs data)
      (list k subr data))))

;; 1. make-array & list->array & list->typed-array must report their own subr name on bad bounds
(write (list 'ctor-subrs
             (cadr (err-info (lambda () (make-array 0 'bad))))
             (cadr (err-info (lambda () (list->array 'bad '(1 2)))))
             (cadr (err-info (lambda () (list->typed-array 'u8 'bad '(1 2)))))))
(newline)

;; 2. transpose-array must report the exact bad axis (5), not the whole list (0 5)
(write (list 'transpose-irritant
             (err-info (lambda () (transpose-array (make-array 0 2 2) 0 5)))))
(newline)

;; 3. enclose-array with a 0-length outer dim alongside a huge outer dim must succeed (0 elements)
(let* ((a (make-array 0 '(0 200000000) '(0 -1) 2))
       (e (enclose-array a 2)))
  (write (list 'enclose-zero-outer
               (array-rank e)
               (array-dimensions e))))
(newline)

;; 4. array-map! & array-index-map! must reject empty read-only strings
(let ((ro-empty (substring/read-only (string-copy "abc") 0 0)))
  (write (list 'ro-empty-map
               (car (err-info (lambda () (array-map! ro-empty (lambda () #\a)))))
               (car (err-info (lambda () (array-index-map! ro-empty (lambda (i) #\a))))))))
(newline)

;; 5. make-shared-array huge span*delta must not overflow __int128 and must reject out-of-range mapping
(let* ((lim (- (expt 2 62) 1))
       (a (make-shared-array (vector 42) (lambda (i) '(0)) (list (- lim) lim))))
  (write (list 'shared-huge-overflow
               (car (err-info (lambda ()
                                (make-shared-array a
                                  (lambda (i) (list (if (= i (- lim)) (- lim) lim)))
                                  (list (- lim) lim))))))))
(newline)

;; 6. array-map! / array-index-map! / list->typed-array on boxed uniform vectors under GC pressure
(let* ((src (make-f64vector 24 2.25))
       (dst (make-f64vector 24 0.0)))
  (array-map! dst (lambda (x) (+ x 1.0)) src)
  (let ((arr (list->typed-array 'f64 2 '((1.5 2.5) (3.5 4.5)))))
    (write (list 'gc-roots-arrays
                 (= (f64vector-ref dst 0) 3.25)
                 (= (f64vector-ref dst 23) 3.25)
                 (array->list arr)))))
(newline)
