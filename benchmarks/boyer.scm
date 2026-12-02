; boyer -- simplified Boyer-Moore theorem prover shape: heavy symbol/list churn.
; Not the full Gabriel boyer (which needs a large source file), but the same
; workload character: deep list recursion, symbolic equality, structure sharing.
(define (truep x) (eq? x #t))
(define (falsep x) (eq? x #f))

(define (subst new old tree)
  (cond ((eq? tree old) new)
        ((pair? tree)
         (cons (subst new old (car tree))
               (subst new old (cdr tree))))
        (else tree)))

(define (count-leaves t)
  (cond ((null? t) 0)
        ((pair? t) (+ (count-leaves (car t)) (count-leaves (cdr t))))
        (else 1)))

(define (assoc-sym x alist)
  (cond ((null? alist) #f)
        ((eq? (car (car alist)) x) (car alist))
        (else (assoc-sym x (cdr alist)))))

(define (build-term n)
  (let loop ((i 0) (acc '()))
    (if (= i n)
        acc
        (loop (+ i 1)
              (cons (list 'op i (list 'arg (* i 2) (* i 3))) acc)))))

(define term (build-term 15000))
(display (count-leaves term)) (newline)
(display (count-leaves (subst 'X 'arg term))) (newline)
