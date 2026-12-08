(debug-enable 'debug)
(define (frame-for proc)
  (let ((s (make-stack #t)))
    (let loop ((i 0))
      (and (< i (stack-length s))
           (let ((f (stack-ref s i)))
             (if (and (frame-procedure? f) (eq? (frame-procedure f) proc))
                 f
                 (loop (+ i 1))))))))

(define (observe first . rest)
  (let ((f (frame-for observe)))
    (set! first 'changed)
    (set! rest '(new))
    ;; The original frame and a fresh view refer to the same active call.
    (list (frame-arguments f) (frame-arguments (frame-for observe)))))

(write (observe 'original 'a 'b))
(newline)
