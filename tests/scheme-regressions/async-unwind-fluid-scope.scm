(define setting (make-fluid))
(fluid-set! setting 'outer)

(define (observed escape?)
  (let ((seen #f))
    (call/cc
     (lambda (leave)
       (with-fluid* setting 'inner
         (lambda ()
           (call-with-blocked-asyncs
            (lambda ()
              (system-async-mark (lambda () (set! seen (fluid-ref setting))))
              (if escape? (leave 'done))))))))
    seen))

;; In both paths the async block ends inside the fluid binding.
(write (observed #f)) (newline)
(write (observed #t)) (newline)
