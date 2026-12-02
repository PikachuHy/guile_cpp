;; The child holds the data pipe open until two seconds after the parent
;; arms its one-second alarm. Closing the pipe then releases a stuck read.
(define data (pipe))
(define start (pipe))
(define child (primitive-fork))

(if (zero? child)
    (begin
      (close-port (car data))
      (close-port (cdr start))
      (read-char (car start))
      (close-port (car start))
      (sleep 2)
      (close-port (cdr data))
      (primitive-exit 0)))

(close-port (cdr data))
(close-port (car start))
(define previous (sigaction SIGALRM))

(dynamic-wind
  (lambda () (sigaction SIGALRM (lambda (signo) (throw 'alarm-fired))))
  (lambda ()
    (write
      (catch 'alarm-fired
        (lambda ()
          (let ((result (catch 'alarm-fired
                          (lambda ()
                            (alarm 1)
                            (close-port (cdr start))
                            (read-char (car data))
                            'read-returned)
                          (lambda args
                            (if (char-ready? (car data))
                                'after-pipe-closed
                                'inside-read)))))
            ;; Let a queued callback run after the inner catch has exited.
            (select '() '() '() 0)
            result))
        (lambda args 'after-read)))
    (newline))
  (lambda ()
    (alarm 0)
    (sigaction SIGALRM (car previous) (cdr previous))
    (if (not (port-closed? (cdr start))) (close-port (cdr start)))
    (close-port (car data))
    (waitpid child)))
