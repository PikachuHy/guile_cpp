(define (input-with c)
  (let ((ends (pipe)))
    (write-char c (cdr ends))
    (close-port (cdr ends))
    (car ends)))

(let* ((src (input-with #\S))
       (dst (input-with #\D))
       (target (fileno dst)))
  (define (next p) (let ((c (read-char p))) (if (eof-object? c) 'eof c)))
  ;; Only the two private pipe ends participate in the move.
  (write (catch #t
           (lambda ()
             (move->fdes src target)
             (let* ((moved-aside (not (= target (fileno dst))))
                    (d (next dst))
                    (s (next src)))
               (list moved-aside d s)))
           (lambda (key . args) key)))
  (newline)
  (close-port dst)
  (catch 'system-error (lambda () (close-port src)) (lambda args #f)))

;; The primitive reports a move to the same descriptor as a no-op.
(let ((p (input-with #\Z)))
  (write (catch #t
           (lambda ()
             (let ((result (primitive-move->fdes p (fileno p))))
               (list (eq? #f result) (port-revealed p))))
           (lambda (key . args) key)))
  (newline)
  (close-port p))
