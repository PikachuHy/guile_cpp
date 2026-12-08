;; R82: cyclic macro-produced AST forms in bc_compiler / bc_escape
;; (let*, cond, case, curried define, internal curried define, calls)
;; and GC-safe AST desugaring (generalized set!, curried define, named let, reify-env).

(define (catch-key thunk)
  (catch #t
    thunk
    (lambda (key . args) key)))

;; 1. Cyclic let* bindings
(define mk-cyc-letstar
  (procedure->macro
   (lambda (e env)
     (let ((b (list (list 'x 1))))
       (set-cdr! b b)
       (list 'let* b 'x)))))

;; 2. Cyclic cond clauses
(define mk-cyc-cond
  (procedure->macro
   (lambda (e env)
     (let ((c (list (list #f 1))))
       (set-cdr! c c)
       (cons 'cond c)))))

;; 3. Cyclic case clauses
(define mk-cyc-case
  (procedure->macro
   (lambda (e env)
     (let ((c (list (list '(1) 'one))))
       (set-cdr! c c)
       (cons 'case (cons 2 c))))))

;; 4. Cyclic curried define target (car-cycle)
(define mk-cyc-define
  (procedure->macro
   (lambda (e env)
     (let ((t (list 'f 'x)))
       (set-car! t t)
       (list 'define t 'x)))))

;; 5. Cyclic internal curried define target inside lambda
(define mk-cyc-internal-define
  (procedure->macro
   (lambda (e env)
     (let ((t (list 'f 'x)))
       (set-car! t t)
       (list 'lambda '() (list 'define t 'x) 1)))))

;; 6. Cyclic call argument list (fast builtin + general call)
(define mk-cyc-fast-call
  (procedure->macro
   (lambda (e env)
     (let ((args (list 1)))
       (set-cdr! args args)
       (cons '+ args)))))

(define mk-cyc-gen-call
  (procedure->macro
   (lambda (e env)
     (let ((args (list 1)))
       (set-cdr! args args)
       (cons 'list args)))))

(write (catch-key (lambda () (eval '(mk-cyc-letstar) (interaction-environment))))) (newline)
(write (catch-key (lambda () (eval '(mk-cyc-cond) (interaction-environment))))) (newline)
(write (catch-key (lambda () (eval '(mk-cyc-case) (interaction-environment))))) (newline)
(write (catch-key (lambda () (eval '(mk-cyc-define) (interaction-environment))))) (newline)
(write (catch-key (lambda () ((eval '(mk-cyc-internal-define) (interaction-environment)))))) (newline)
(write (catch-key (lambda () (eval '(mk-cyc-fast-call) (interaction-environment))))) (newline)
(write (catch-key (lambda () (eval '(mk-cyc-gen-call) (interaction-environment))))) (newline)

;; 7. GC-safe AST desugaring: generalized set!, curried define, internal curried define,
;; non-inlined named let, and reify-env / dynamic macro check under GC_ZEAL.
(define v (vector 10 20 30))
(set! (vector-ref v 1) 99)
(write (vector-ref v 1)) (newline)

(define (((curry3 a) b) c) (+ a b c))
(write (((curry3 10) 20) 30)) (newline)

(define (with-internal-curry x)
  (define ((adder a) b) (+ a b x))
  ((adder 5) 7))
(write (with-internal-curry 100)) (newline)

(define (named-let-escape n)
  (let loop ((i n))
    (if (= i 0)
        (lambda () loop)
        (loop (- i 1)))))
(write (procedure? ((named-let-escape 3)))) (newline)
