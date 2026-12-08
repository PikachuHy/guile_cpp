(debug-enable 'debug)

(define (observe continuation)
  (let ((frame (last-stack-frame continuation)))
    (list (frame? frame)
          (catch #t
            (lambda () (frame-next frame))
            (lambda (key . args) key))
          (catch #t
            (lambda () (frame-previous frame))
            (lambda (key . args) key)))))

(write (call/cc observe))
(newline)
