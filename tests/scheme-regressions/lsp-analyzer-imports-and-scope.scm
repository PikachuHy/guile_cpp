;; Round 105: guile-lsp/analyzer.scm semantic analysis fixes:
;; 1. #:select (sym (orig . alias)) and #:autoload (mod) (syms...) in imports.
;; 2. let-values evaluates all RHS expressions in outer env (unlike let*-values).
;; 3. and-let* 1-element clause ((expr)) is an expression test, not a variable binding.
;; 4. define-method records references to the method name and class specializers.

(define *repo-root* (dirname (dirname (dirname (car (command-line))))))
(set! %load-path (cons (string-append *repo-root* "/lsp") %load-path))
(use-modules (guile-lsp parser)
             (guile-lsp analyzer))

(define (mock-resolver mod-parts)
  (cond
    ((equal? mod-parts '("my" "mod")) '("alpha" "beta" "gamma"))
    ((equal? mod-parts '("my" "lazy")) '("lazy-fn" "other-fn"))
    (else #f)))

(define (diag-codes ana)
  (map diag-code (analysis-diagnostics ana)))

;; 1. #:select with rename & #:autoload
(define src-imports
  "(define-module (test imp)
     #:use-module ((my mod) #:select (alpha (beta . my-beta)))
     #:autoload (my lazy) (lazy-fn))
   (define (use-it)
     (list alpha my-beta lazy-fn))")
(define ana-imp (analyze-guile-document "file:///t1.scm" src-imports mock-resolver))
(define imp-table (analysis-imported-syms ana-imp))
(define r-imp
  (list (diag-codes ana-imp)
        (hash-ref imp-table "alpha" #f)
        (hash-ref imp-table "my-beta" #f)
        (hash-ref imp-table "gamma" #f)
        (hash-ref imp-table "lazy-fn" #f)
        (hash-ref imp-table "other-fn" #f)))

;; 2. let-values outer-env scoping vs let*-values
(define src-lv
  "(define (f)
     (let-values (((x) 1) ((y) x))
       (+ x y)))")
(define ana-lv (analyze-guile-document "file:///t2.scm" src-lv #f))
(define r-lv (diag-codes ana-lv))

;; 3. and-let* single-element test clause ((flag)) must reference outer flag, not bind it
(define src-al
  "(define (g flag)
     (and-let* ((flag) (y 2))
       (+ flag y)))")
(define ana-al (analyze-guile-document "file:///t3.scm" src-al #f))
(define flag-bindings
  (let loop ((bs (analysis-bindings ana-al)) (n 0))
    (if (null? bs) n
        (loop (cdr bs) (if (string=? (binding-name (car bs)) "flag") (+ n 1) n)))))

;; 4. define-method records reference to class specializer <my-cls>
(define src-dm
  "(define-class <my-cls> ())
   (define-method (show (x <my-cls>)) x)")
(define ana-dm (analyze-guile-document "file:///t4.scm" src-dm #f))
(define cls-b (hash-ref (analysis-top-bindings ana-dm) "<my-cls>" #f))
(define cls-ref-count
  (let loop ((rs (analysis-references ana-dm)) (n 0))
    (if (null? rs) n
        (loop (cdr rs)
              (if (and cls-b (equal? (ref-target-id (car rs)) (binding-id cls-b)))
                  (+ n 1) n)))))

(write (list r-imp r-lv flag-bindings cls-ref-count))
(newline)
