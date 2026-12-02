(debug-enable 'debug)
(define (inspect k)
  (let* ((full (make-stack k))
         (depth (stack-length full)))
    (list (> depth 0) (not (make-stack k depth)))))

;; Capturing inside the argument to write leaves a frame to trim.
(write (call-with-current-continuation inspect)) (newline)
