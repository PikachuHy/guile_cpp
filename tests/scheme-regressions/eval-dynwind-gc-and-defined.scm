;; Review R75: src/eval.cpp switch_dynwind stale `node` / `dw` GC UAF across
;; before-thunk & swap_fluid_node, fast-path after-thunk compile rooting,
;; defined? invalid 2nd argument validation, and primitive_eval / eval_string rooting

(define (err-key thunk)
  (catch #t (lambda () (list 'ok (thunk))) (lambda (k . a) (list 'err k))))

;; 1. defined? second arg must be #f, module, or lexical env (list/pair), NOT int/string
(let ((d1 (err-key (lambda () (defined? 'car 42))))
      (d2 (err-key (lambda () (defined? 'car "bad"))))
      (d3 (defined? 'car #f))
      (d4 (defined? 'car (current-module)))
      (d5 (let ((x 1)) (defined? 'x (the-environment)))))
  (write (list 'defined-arg d1 d2 d3 d4 d5))
  (newline))

;; 2. Re-entering a young-gen dynamic-wind via call/cc where the `before` thunk
;;    allocates heavily (moving the DynWindObj in young-gen under GC / GC_ZEAL!).
;;    Previously `vm().current_dynwind = node` installed the stale from-space DynWindObj!
(let ((log '())
      (saved-k #f)
      (reentered #f)
      (fl (make-fluid 0)))
  (let ((res
         (with-fluid* fl 10
           (lambda ()
             (dynamic-wind
               (lambda ()
                 (set! log (cons (list 'before (fluid-ref fl)) log))
                 ;; Allocate heavily to force young-gen evacuation of DynWindObj
                 (let loop ((i 0) (acc '()))
                   (if (= i 150) (length acc) (loop (+ i 1) (cons (make-string 16 #\x) acc)))))
               (lambda ()
                 (call-with-current-continuation
                   (lambda (k)
                     (set! saved-k k)
                     'first)))
               (lambda ()
                 (set! log (cons (list 'after (fluid-ref fl)) log))))))))
    (if (not reentered)
        (begin
          (set! reentered #t)
          (saved-k 'second))
        (begin
          (write (list 'dynwind-gc res (reverse log)))
          (newline)))))
