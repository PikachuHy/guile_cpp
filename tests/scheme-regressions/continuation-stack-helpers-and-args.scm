;; R90: (make-stack k) on a captured continuation must skip internal synthetic
;; helper frames (`is_internal_helper`) and reconstruct `frame-arguments`
;; (including boxed & variadic rest formals) from the continuation snapshot.

(define saved-k #f)

(define (leaf-fn a b . rest)
  (let ((capture (lambda () (+ a b))))
    (list (call-with-current-continuation
            (lambda (k) (set! saved-k k) (+ a b)))
          (capture)
          rest)))

(define (mid-fn x)
  (catch 'boom
    (lambda () (list (leaf-fn x (+ x 1) 'r1 'r2)))
    (lambda args args)))

(mid-fn 10)

(define st (make-stack saved-k))
(define frames-info
  (let loop ((i 0) (acc '()))
    (if (< i (stack-length st))
        (let* ((fr (stack-ref st i))
               (p (frame-procedure fr))
               (nm (if (procedure? p) (procedure-name p) #f)))
          (loop (+ i 1) (cons (list nm (frame-arguments fr)) acc)))
        (reverse acc))))

;; Locate `leaf-fn` and verify its arguments are (10 11 r1 r2),
;; and verify no unnamed internal catch_helper leaked between leaf-fn and top!
(define leaf-entry (assq 'leaf-fn frames-info))
;; Also verify the anonymous catch body thunk is present (not catch_helper + top_begin_helper).
(define helper-count
  (let loop ((l frames-info) (n 0))
    (if (null? l) n
        (loop (cdr l) (if (eq? (caar l) #f) (+ n 1) n)))))

(write (list leaf-entry helper-count))
(newline)
