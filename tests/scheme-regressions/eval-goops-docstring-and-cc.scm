;; Regression: lambda docstring before internal define (srfi-35), case improper body SIGSEGV,
;; hygienic generalized set!, thunk? on procedure-with-setter/eval-closure,
;; GOOPS generic call/cc capture/re-invoke, and GOOPS generic tail recursion.
(use-modules (oop goops) (srfi srfi-17))
(define (err-key thunk) (catch #t thunk (lambda (k . a) k)))

;; 1. Docstring before internal define
(define (with-doc x)
  "Docstring before internal define."
  (define (helper y) (+ x y))
  (helper 10))
(define r-doc (list (with-doc 5) (procedure-documentation with-doc)))

;; 2. Improper case clause body must throw syntax-error (not SIGSEGV)
(define r-case (err-key (lambda () (eval '(case 1 ((1) 2 . 3)) (interaction-environment)))))

;; 3. Hygienic generalized set! & improper target syntax-error
(define r-set
  (list (let ((setter 42) (p (cons 1 2))) (set! (car p) 99) p)
        (symbol? (err-key (lambda () (eval '(set! (car . 1) 2) (interaction-environment)))))))

;; 4. thunk? on non-thunk procedure-with-setter & eval-closure
(define r-thunk
  (list (thunk? (make-procedure-with-setter car set-car!))
        (thunk? (module-eval-closure (current-module)))))

;; 5. GOOPS generic call/cc capture & re-invocation + proper tail recursion
(define-generic g-cc)
(define saved-k #f)
(define-method (g-cc (n <integer>))
  (call/cc (lambda (k) (set! saved-k k) (+ n 1))))
(define r-goops-cc
  (let ((results '()))
    (let ((v (+ 100 (g-cc 10))))
      (set! results (cons v results))
      (if (= (length results) 1) (saved-k 50) (reverse results)))))

(define-generic count-down)
(define-method (count-down (n <integer>))
  (if (= n 0) 'done (count-down (- n 1))))
(define r-goops-tr (count-down 5000))

(write (list r-doc r-case r-set r-thunk r-goops-cc r-goops-tr))
(newline)
