;; R51: numbers.cpp comparison validation/subr names, scm_to_double arg pos, require_1arg_procedure ProcWithSetterObj

(use-modules (srfi srfi-1) (srfi srfi-13))

(define (catch-err thunk)
  (catch #t
    (lambda () (list 'ok (thunk) #f #f))
    (lambda (key . args)
      (list 'err key
            (and (pair? args) (car args))
            (and (pair? args) (pair? (cdr args)) (pair? (cddr args)) (caddr args))))))

;; 1. Short-circuited comparisons must still validate trailing arguments and report exact subr & pos
(write
 (list 'cmp-validate
       (let ((r (catch-err (lambda () (= 1 2 'bad)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (< 2 1 'bad)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (<= 2 1 'bad)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (> 1 2 'bad)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (>= 1 2 'bad)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (>= 1 'bad)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))))
(newline)

;; 2. Exact arg positions for max/min/make-rectangular/make-polar/atan/expt/$expt/$atan2
(write
 (list 'arg-pos
       (let ((r (catch-err (lambda () (max 1 2 'bad)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (min 1 2 'bad)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (make-rectangular 1 'bad)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (make-polar 1 'bad)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (atan 1 'bad)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () (expt 2.0 'bad)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () ($expt 2 'bad)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))
       (let ((r (catch-err (lambda () ($atan2 1 'bad)))))
         (list (car r) (cadr r) (caddr r) (and (pair? (cadddr r)) (car (cadddr r)))))))
(newline)

;; 3. require_1arg_procedure must unwrap ProcWithSetterObj (e.g. string-count on empty string)
(let ((pws2 (make-procedure-with-setter (lambda (x y) #t) (lambda (x v) v)))
      (pws1 (make-procedure-with-setter (lambda (c) (char=? c #\a)) (lambda (x v) v))))
  (write
   (list 'pws-arity
         (let ((r (catch-err (lambda () (string-count "" pws2)))))
           (list (car r) (cadr r) (caddr r)))
         (string-count "abac" pws1)))
  (newline))
