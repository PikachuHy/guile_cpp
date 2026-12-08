;; R81: quasiquote top-level/dotted unquote-splicing, nested depth decrement,
;; cyclic macro-generated quasiquote templates, and vector splice GC rooting.

(define (catch-key thunk)
  (catch #t
    thunk
    (lambda (key . args) key)))

;; 1. Top-level unquote-splicing at depth 0 must be a syntax-error.
(write (catch-key
        (lambda ()
          (eval '(quasiquote (unquote-splicing '(1 2)))
                (interaction-environment)))))
(newline)

;; 2. Dotted-tail unquote-splicing at depth 0 must be a syntax-error.
(write (catch-key
        (lambda ()
          (eval '(quasiquote (a . (unquote-splicing '(1 2))))
                (interaction-environment)))))
(newline)

;; 3. Malformed unquote-splicing arity in dotted position must be a syntax-error.
(write (catch-key
        (lambda ()
          (eval '(quasiquote (a . (unquote-splicing)))
                (interaction-environment)))))
(newline)

;; 4. Nested quasiquote with dotted/top-level unquote-splicing must decrement depth.
(write (let ((x 42))
         (quasiquote (quasiquote (a . (unquote-splicing (unquote x)))))))
(newline)
(write (let ((x '(1 2)))
         (quasiquote (quasiquote (unquote-splicing (unquote x))))))
(newline)

;; 5. Cyclic quasiquote pair and vector templates returned by procedure->macro
;; must raise syntax-error instead of overflowing the C++ stack.
(define mk-cyc-qq-pair
  (procedure->macro
   (lambda (e env)
     (let ((p (list 'a)))
       (set-cdr! p p)
       (list 'quasiquote p)))))

(define mk-cyc-qq-vec
  (procedure->macro
   (lambda (e env)
     (let ((v (vector 'a)))
       (vector-set! v 0 v)
       (list 'quasiquote v)))))

(write (catch-key
        (lambda ()
          (eval '(mk-cyc-qq-pair) (interaction-environment)))))
(newline)
(write (catch-key
        (lambda ()
          (eval '(mk-cyc-qq-vec) (interaction-environment)))))
(newline)

;; 6. Vector quasiquote with splicing & nested allocations (tests GC safety & order).
(define (make-vec a b)
  `#(,(cons a b) ,@(list (string-append "k-" (number->string a)) (+ b 0.5)) (tail ,a)))
(write (make-vec 7 2))
(newline)
(write (let ((x '(10 20))) ``#(a ,@,x b)))
(newline)
