;; Review R71: src/modules.cpp compact struct in module-uses,
;; module-import-interface diamond/cycle duplicate binder calls & GC rooting,
;; eval_closure_lookup / module_variable_uncached / define_sym GC rooting

(use-modules (srfi srfi-9))

(define-record-type <r71-rec>
  (make-r71-rec a b c d e)
  r71-rec?
  (a r71-a) (b r71-b) (c r71-c) (d r71-d) (e r71-e))

;; 1. Compact struct (SRFI-9 record) in module-uses must not crash or read OOB
;;    in module-import-interface or module_variable_uncached (re-entrant lookup).
(let* ((rec (make-r71-rec 1 2 3 4 5))
       (m (make-module 7 '()))
       (m2 (make-module 7 '()))
       (nested-res #f))
  (set-module-uses! m2 (list rec))
  (set-module-binder! m (lambda (mod sym definep)
                          (set! nested-res ((standard-eval-closure m2) sym #f))
                          #f))
  (set-module-uses! m (list rec))
  (let ((r1 (module-import-interface m 'nonexistent-r71))
        (r2 ((standard-eval-closure m) 'nonexistent-r71 #f)))
    (write (list 'compact-uses r1 r2 nested-res))
    (newline)))

;; 2. Diamond / cyclic uses in module-import-interface must visit each interface
;;    at most once (no duplicate binder calls) and survive GC inside binder.
(let* ((calls 0)
       (leaf (make-module 7 '()))
       (mid1 (make-module 7 (list leaf)))
       (mid2 (make-module 7 (list leaf)))
       (top (make-module 7 (list mid1 mid2))))
  ;; Also make leaf self-cyclic!
  (set-module-uses! leaf (list leaf))
  (set-module-binder! leaf
                      (lambda (mod sym definep)
                        (set! calls (+ calls 1))
                        ;; Allocate to trigger minor GC under zeal
                        (let loop ((i 0) (acc '()))
                          (if (= i 40) #f (loop (+ i 1) (cons i acc))))))
  (let ((res (module-import-interface top (string->symbol (string-append "miss-" "r71")))))
    (write (list 'diamond-cycle calls res))
    (newline)))

;; 3. eval_closure_lookup with definep=#t when module binder allocates & triggers GC
;;    (tests rooting of EvalClosureObj, sym, and mod across module_variable call)
(let* ((m (make-module 7 '()))
       (ec (standard-eval-closure m))
       (sym (string->symbol (string-append "fresh-def-" "r71"))))
  (set-module-binder! m
                      (lambda (mod s definep)
                        ;; Allocate heavily so young-gen EvalClosureObj & sym move on GC
                        (let loop ((i 0) (acc '()))
                          (if (= i 100) #f (loop (+ i 1) (cons (make-string 16 #\a) acc))))))
  (let ((v (ec sym #t)))
    (variable-set! v 'ok-r71)
    (write (list 'eval-closure-def (variable? v) (variable-ref (module-variable m sym))))
    (newline)))
