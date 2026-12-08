;; Round 13 review regressions (src/vectors.cpp):
;; 1. vector-ref / vector-set! must validate arg 1 (vector) before arg 2 (index)
;; 2. vector-move-left! / vector-move-right! must report exact out-of-range irritant
;; 3. vector->list / make-vector / vector-copy / list->weak-vector GC rooting under GC zeal

(use-modules (ice-9 weak-vector))

(define (wta-pos th)
  (catch (quote wrong-type-arg)
    th
    (lambda (k subr fmt args data) (car args))))

(define (oor-irritant th)
  (catch (quote out-of-range)
    th
    (lambda (k subr fmt args data) (car data))))

(define p-ref (wta-pos (lambda () (vector-ref (quote not-a-vec) (quote not-an-int)))))
(define p-set (wta-pos (lambda () (vector-set! (quote not-a-vec) (quote not-an-int) 99))))

(define v1 (vector 1 2 3))
(define v2 (vector 10 20))
(define ir-ml-e1 (oor-irritant (lambda () (vector-move-left! v1 0 99 v2 0))))
(define ir-ml-s2 (oor-irritant (lambda () (vector-move-left! v1 0 1 v2 99))))
(define ir-ml-fit (oor-irritant (lambda () (vector-move-left! v1 0 3 v2 0))))
(define ir-mr-e1 (oor-irritant (lambda () (vector-move-right! v1 0 99 v2 0))))
(define ir-mr-s2 (oor-irritant (lambda () (vector-move-right! v1 0 1 v2 99))))

(define gc-ok
  (let* ((a (make-vector 8 (cons 1 2)))
         (b (vector-copy a))
         (l (vector->list b))
         (w (list->weak-vector l)))
    (and (= (length l) 8)
         (equal? (car l) (cons 1 2))
         (equal? (vector-ref w 7) (cons 1 2)))))

(write (list p-ref p-set ir-ml-e1 ir-ml-s2 ir-ml-fit ir-mr-e1 ir-mr-s2 gc-ok))
(newline)
