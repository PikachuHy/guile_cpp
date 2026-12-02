;; A failed flush leaves the file port open.
(sigaction SIGPIPE SIG_IGN)
(let* ((ends (pipe))
       (output (cdr ends)))
  (setvbuf output _IOFBF)
  (close-port (car ends))
  (display "ab" output)
  (write (catch 'system-error
           (lambda () (close-port output))
           (lambda (key . args) key))) (newline)
  (write (port-closed? output)) (newline))

;; A soft port can retry its close hook after a Scheme exception.
(define attempts 0)
(define (finish)
  (set! attempts (+ attempts 1))
  (if (= attempts 1) (throw 'retry) #t))
(let ((output (make-soft-port (vector #f #f #f #f finish) "w")))
  (write (catch 'retry
           (lambda () (close-port output))
           (lambda (key . args) key))) (newline)
  (write (port-closed? output)) (newline)
  (write (close-port output)) (newline)
  (write attempts) (newline))
