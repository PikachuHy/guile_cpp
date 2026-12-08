(debug-enable 'debug)

(define (caller who n)
  (let ((stack (make-stack #t)))
    ;; Find this exact procedure without depending on frame order or depth.
    (let loop ((i 0))
      (if (= i (stack-length stack))
          'no-caller
          (let ((frame (stack-ref stack i)))
            (if (and (frame-procedure? frame)
                     (eq? (frame-procedure frame) caller))
                (frame-arguments frame)
                (loop (+ i 1))))))))

(write (caller 'tag 17)) (newline)
