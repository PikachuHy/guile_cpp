;; Review Round 30: shared-cell merge! cycle/drop guard, weak-vector shared-array sort, eval-string #f module
(use-modules (ice-9 weak-vector))

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr msg margs data)
      (list k subr data))))

;; 1. merge! on identical / shared-tail lists must preserve all elements and never form a cycle
(let* ((x (list 1 3))
       (m1 (merge! x x <))
       (tail (list 3 5))
       (a (cons 1 tail))
       (b (cons 4 tail))
       (m2 (merge! a b <)))
  (write (list 'merge-shared
               (list? m1) (if (list? m1) m1 'cycle)
               (list? m2) (if (list? m2) m2 'cycle))))
(newline)

;; 2. sort / sort! / sorted? / restricted-vector-sort! on 1D shared array over weak-vector
(let* ((wv (make-weak-vector 5 #f)))
  (vector-set! wv 0 50)
  (vector-set! wv 1 30)
  (vector-set! wv 2 10)
  (vector-set! wv 3 40)
  (vector-set! wv 4 20)
  (let ((sv (make-shared-array wv (lambda (i) (list (+ i 1))) 3)))
    (let ((non-dest (sort sv <))
          (was-sorted (sorted? sv <)))
      (restricted-vector-sort! sv < 0 3)
      (let ((after-r (array->list sv)))
        (sort! sv >)
        (write (list 'weak-shared-sort
                     (vector->list non-dest)
                     was-sorted
                     after-r
                     (array->list sv)
                     (vector-ref wv 0)
                     (vector-ref wv 4)))))))
(newline)

;; 3. eval-string with #f optional module uses current-module, and preserves values
(write (list 'eval-string-opt
             (eval-string "(+ 20 22)" #f)
             (call-with-values (lambda () (eval-string "(values 'a 'b 'c)" #f)) list)
             (car (err-info (lambda () (eval-string "1" 'not-a-module))))))
(newline)
