;; Review Round 20: src/options.cpp & src/environments.cpp validation and GC rooting

(define (err-key thunk)
  (catch #t (lambda () (thunk) 'ok) (lambda (k . a) k)))

;; 1. debug-options / eval-options IntArg overflow must throw out-of-range, not truncate to 0
(let ((saved-dbg (debug-options))
      (saved-ev (eval-options)))
  (let ((e1 (err-key (lambda () (debug-options (list 'depth (ash 1 32))))))
        (e2 (err-key (lambda () (debug-options (list 'width (- (ash 1 40)))))))
        (e3 (err-key (lambda () (eval-options (list 'stack (ash 1 35))))))
        (dbg-intact (equal? saved-dbg (debug-options)))
        (ev-intact (equal? saved-ev (eval-options))))
    (write (list 'options-int-bounds e1 e2 e3 dbg-intact ev-intact))
    (newline)))

;; 2. read-options keywords must accept only #f, 'prefix, or 'postfix
(let ((saved-rd (read-options)))
  (let ((e1 (err-key (lambda () (read-options '(keywords 123)))))
        (e2 (err-key (lambda () (read-options '(keywords bogus)))))
        (ok1 (begin (read-options '(keywords prefix)) (cadr (memq 'keywords (read-options)))))
        (ok2 (begin (read-options '(keywords postfix)) (cadr (memq 'keywords (read-options)))))
        (ok3 (begin (read-options '(keywords #f)) (cadr (memq 'keywords (read-options))))))
    (read-options saved-rd)
    (write (list 'read-keywords-validation e1 e2 ok1 ok2 ok3))
    (newline)))

;; 3. add-feature! must require a symbol
(write (list 'add-feature-validation
             (err-key (lambda () (add-feature! 42)))
             (err-key (lambda () (add-feature! "not-a-sym")))))
(newline)

;; 4. make-import-environment must validate conflict-proc is procedure or #f
(let ((e1 (make-leaf-environment))
      (e2 (make-leaf-environment)))
  (environment-define e1 'x 1)
  (environment-define e2 'x 2)
  (write (list 'import-env-validation
               (err-key (lambda () (make-import-environment (list e1 e2) 42)))
               (err-key (lambda () (make-import-environment (list e1 e2) 'bad)))
               (import-environment? (make-import-environment (list e1 e2) #f))
               (import-environment? (make-import-environment (list e1 e2) (lambda (e s l) (car l)))))))
(newline)

;; 5. Environments & options under GC pressure
(let* ((e1 (make-leaf-environment))
       (e2 (make-leaf-environment))
       (ev (make-eval-environment e1 e2))
       (imp (make-import-environment (list e1 e2) (lambda (e s l) (gc) (car l))))
       (exp (make-export-environment imp (lambda (s) (gc) (eq? s 'x)))))
  (environment-define e1 'x 10)
  (environment-define e2 'x 20)
  (environment-define e2 'y 30)
  (let ((folded (environment-fold ev (lambda (s v acc) (gc) (cons (cons s v) acc)) '())))
    (write (list 'env-gc
                 (environment-ref imp 'x)
                 (environment-ref exp 'x)
                 (environment-bound? exp 'y)
                 (length folded)
                 (pair? (read-options-interface 'full))))))
(newline)
