;; R88: L_GLOBAL_REF, L_GLOBAL_SET, L_DEFINE_GLOBAL, and L_CALLCC slow-path
;; must invoke VM::sym2var with a live ExecAct so custom module-binders see the
;; full calling stack in (make-stack #t) and can capture/invoke continuations.
;; Also exercises L_CALLCC rooting & stack growth under GC_ZEAL.

(define bm (make-module 31 (list (resolve-interface '(guile)))))

(define ref-frames 0)
(define set-frames 0)
(define def-frames 0)
(define ref-var (make-variable 100))
(define set-var (make-variable 200))
(define def-var (make-variable 300))

(set-module-binder! bm
  (lambda (m sym def?)
    (cond
      ((eq? sym 'r88-ref-sym)
       (set! ref-frames (stack-length (make-stack #t)))
       ref-var)
      ((eq? sym 'r88-set-sym)
       (set! set-frames (stack-length (make-stack #t)))
       set-var)
      ((eq? sym 'r88-def-sym)
       (set! def-frames (stack-length (make-stack #t)))
       def-var)
      (else #f))))

(define (check-ref)
  (let ((f (eval '(lambda ()
                    (define (lvl3) r88-ref-sym)
                    (define (lvl2) (list (lvl3)))
                    (define (lvl1) (list (lvl2)))
                    (lvl1))
                 bm)))
    (f)))

(define (check-set)
  (let ((f (eval '(lambda ()
                    (define (lvl3) (set! r88-set-sym 222) r88-set-sym)
                    (define (lvl2) (list (lvl3)))
                    (define (lvl1) (list (lvl2)))
                    (lvl1))
                 bm)))
    (f)))

(define bm-def (make-module 31 (list (resolve-interface '(guile)))))
(let ((orig-ec (module-eval-closure bm-def)))
  (set-module-eval-closure! bm-def
    (lambda (sym def?)
      (if (eq? sym 'r88-def-sym)
          (begin
            (if def? (set! def-frames (stack-length (make-stack #t))))
            def-var)
          (orig-ec sym def?)))))

(define (check-def)
  (list (eval '(begin (define r88-def-sym 333) r88-def-sym) bm-def)))

(define r-ref (check-ref))
(define r-set (check-set))
(define r-def (check-def))

;; Also test L_CALLCC in both tail and non-tail positions with deep nesting.
(define (cc-test n)
  (if (= n 0)
      (call/cc (lambda (k) (k 77)))
      (+ 1 (call/cc (lambda (k) (k (cc-test (- n 1))))))))

(write (list r-ref (> ref-frames 3)
             r-set (> set-frames 3)
             r-def (> def-frames 1)
             (cc-test 25)))
(newline)
