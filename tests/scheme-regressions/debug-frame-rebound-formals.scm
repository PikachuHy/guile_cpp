(debug-enable 'debug)

(define (arguments-of proc)
  (let ((stack (make-stack #t)))
    (let loop ((i 0))
      (if (= i (stack-length stack))
          'missing
          (let ((frame (stack-ref stack i)))
            (if (and (frame-procedure? frame)
                     (eq? (frame-procedure frame) proc))
                (frame-arguments frame)
                (loop (+ i 1))))))))

(define (inspect first . rest)
  (set! first 'changed)
  (set! rest '(new-tail))
  ;; Keep this frame active while inspecting its arguments.
  (list first rest (arguments-of inspect)))

(write (inspect 'original 'b 'c))
(newline)
