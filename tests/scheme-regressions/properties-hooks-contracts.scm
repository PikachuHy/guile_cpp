;; Review Round 19: src/properties.cpp primitive-property validation, pws docs, alist validation, and GC rooting

(define (err-subr thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr . r) (list k subr))))

;; 1. primitive-property-* must validate that cdr(prop) is a hash-table
(write (list 'prim-prop-validation
             (err-subr (lambda () (primitive-property-ref (cons #f 42) 'a)))
             (err-subr (lambda () (primitive-property-set! (cons #f 42) 'a 1)))
             (err-subr (lambda () (primitive-property-del! (cons #f 42) 'a)))))
(newline)

;; 2. procedure-documentation unwraps procedure-with-setter (including nested)
(let* ((g (lambda (x) "getter doc" x))
       (s (lambda (x v) v))
       (pws1 (make-procedure-with-setter g s))
       (pws2 (make-procedure-with-setter pws1 s)))
  (write (list 'pws-doc
               (procedure-documentation g)
               (procedure-documentation pws1)
               (procedure-documentation pws2))))
(newline)

;; 3. set-procedure-properties! and set-source-properties! must reject non-alist lists
(let ((f (lambda (x) x))
      (p (cons 1 2)))
  (set-procedure-property! f 'name 'my-f)
  (set-source-property! p 'line 42)
  (write (list 'alist-validation
               (err-subr (lambda () (set-procedure-properties! f '(1 2 3))))
               (procedure-name f)
               (err-subr (lambda () (set-source-properties! p '(1 2))))
               (err-subr (lambda () (set-source-properties! p 99)))
               (source-property p 'line))))
(newline)

;; 4. Properties, source-properties, procedure-source, and hooks under GC pressure
(let ((h (make-hook 1))
      (log '())
      (f (lambda (x) "f-doc" (+ x 1)))
      (p (cons 'a 'b)))
  (add-hook! h (lambda (x) (set! log (cons (list 'a x) log))))
  (add-hook! h (lambda (x) (set! log (cons (list 'b x) log))) #t)
  (run-hook h 7)
  (set-source-property! p 'filename "test.scm")
  (set-source-property! p 'line 10)
  (set-object-property! p 'tag 'v1)
  (set-procedure-property! f 'custom 'c1)
  (write (list 'props-hooks-gc
               (reverse log)
               (source-property p 'filename)
               (source-property p 'line)
               (object-property p 'tag)
               (procedure-property f 'custom)
               (pair? (procedure-source f)))))
(newline)
