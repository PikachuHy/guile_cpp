;; hof_closure_fusion.scm -- Higher-order compiler pass with multi-upvalue closures,
;; 1-list & 2-list map/for-each/fold/every/any, has_rest helpers, and apply.
(use-modules (srfi srfi-1))

(define (emit-node tag . args)
  (let loop ((xs args) (s 0))
    (if (null? xs) (+ s tag) (loop (cdr xs) (+ s (car xs))))))

(define (run-pass xs ys)
  (let ((k0 3) (k1 5) (k2 7) (k3 11) (k4 13) (k5 17)
        (k6 19) (k7 23) (k8 29) (k9 31) (k10 37) (k11 41)
        (acc 0))
    (define (combine x y)
      (+ (* x k0) (* y k1) k2 k3 k4 k5 k6 k7 k8 k9 k10 k11))
    (let* ((zs (map (lambda (x y) (combine x y)) xs ys))
           (ws (map (lambda (z) (emit-node 1 z k0)) zs))
           (ok (every (lambda (w) (> w 0)) ws))
           (hit (any (lambda (w) (and (= (modulo w 7) 0) w)) ws)))
      (for-each (lambda (z w) (set! acc (+ acc (modulo (+ z w) 1009)))) zs ws)
      (let ((fsum (fold (lambda (w s) (+ s (modulo w 251))) 0 ws)))
        (+ acc fsum (if ok 1 0) (or hit 0) (apply emit-node 2 '(10 20 30)))))))

(define (run-bench rounds)
  (let ((xs (iota 400 1))
        (ys (iota 400 2))
        (total 0))
    (do ((r 0 (+ r 1))) ((= r rounds))
      (set! total (+ total (run-pass xs ys))))
    total))

(display (run-bench 80))
(newline)
