;; Review Round 36: peek-char/write-char errors, make-soft-port callback validation, soft-port & void-port GC safety

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr msg margs data)
      (list k subr margs data))))

;; 1. peek-char must report "peek-char"; write-char must report position 2 for closed/input port
(let ((in (open-input-string "hi"))
      (out (open-output-string))
      (c-in (open-input-string "hi"))
      (c-out (open-output-string)))
  (close-input-port c-in)
  (close-output-port c-out)
  (let ((e1 (err-info (lambda () (peek-char out))))
        (e2 (err-info (lambda () (peek-char c-in))))
        (e3 (err-info (lambda () (write-char #\a in))))
        (e4 (err-info (lambda () (write-char #\a c-out)))))
    (write (list 'char-io-errors
                 (list (car e1) (cadr e1))
                 (list (car e2) (cadr e2))
                 (list (car e3) (cadr e3) (car (caddr e3)))
                 (list (car e4) (cadr e4) (car (caddr e4)))))))
(newline)

;; 2. make-soft-port must reject non-procedure, non-#f entries in the callback vector
(write (list 'soft-port-validation
             (car (err-info (lambda () (make-soft-port (vector 123 #f #f #f #f) "w"))))
             (car (err-info (lambda () (make-soft-port (vector #f 'bad #f #f #f) "w"))))
             (car (err-info (lambda () (make-soft-port (vector #f #f #f #f #f 99) "r"))))))
(newline)

;; 3. Soft port callbacks triggering (gc) during putc/puts/getc/close + %make-void-port under GC pressure
(let* ((log '())
       (sp (make-soft-port
            (vector (lambda (c) (gc) (set! log (cons c log)))
                    (lambda (s) (gc) (set! log (cons s log)))
                    (lambda () (gc) (set! log (cons 'flush log)))
                    (lambda () (gc) #\z)
                    (lambda () (gc) (set! log (cons 'close log)) #t))
            "r+"))
       (vp (%make-void-port "r+")))
  (write-char #\A sp)
  (display "BC" sp)
  (let ((ch (read-char sp)))
    (close-port sp)
    (display "ignored" vp)
    (let ((veof (read-char vp)))
      (close-port vp)
      (write (list 'soft-and-void-gc ch (eof-object? veof) (reverse log))))))
(newline)
