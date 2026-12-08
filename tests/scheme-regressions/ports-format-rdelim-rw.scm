;; Review Round 35: src/ports.cpp simple-format, rdelim (%read-line, write-line, %read-delimited!), rw partial irritants & GC roots
(use-modules (ice-9 rdelim) (ice-9 rw))

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr msg margs data)
      (list k subr data))))

;; 1. %read-line and write-line must report their own subr name on closed / wrong-direction ports
(let ((in (open-input-string "hello"))
      (out (open-output-string))
      (c-in (open-input-string "hi"))
      (c-out (open-output-string)))
  (close-input-port c-in)
  (close-output-port c-out)
  (let ((e1 (err-info (lambda () (%read-line out))))
        (e2 (err-info (lambda () (%read-line c-in))))
        (e3 (err-info (lambda () (write-line "x" in))))
        (e4 (err-info (lambda () (write-line "x" c-out)))))
    (write (list 'rdelim-subrs
                 (list (car e1) (cadr e1))
                 (list (car e2) (cadr e2))
                 (list (car e3) (cadr e3))
                 (list (car e4) (cadr e4))))))
(newline)

;; 2. read-string!/partial and write-string/partial must blame exact out-of-range irritant (start vs end)
(let ((buf (string-copy "abcd")))
  (write (list 'rw-irritants
               (err-info (lambda () (read-string!/partial buf (current-input-port) -1 2)))
               (err-info (lambda () (read-string!/partial buf (current-input-port) 0 99)))
               (err-info (lambda () (read-string!/partial buf (current-input-port) 3 1)))
               (err-info (lambda () (write-string/partial "abcd" (current-output-port) -1 2)))
               (err-info (lambda () (write-string/partial "abcd" (current-output-port) 0 99)))
               (err-info (lambda () (write-string/partial "abcd" (current-output-port) 3 1))))))
(newline)

;; 3. simple-format #f with GC-triggering custom struct printer & %read-line / %read-delimited! on GC-triggering soft port
(let* ((vt (make-vtable-vtable "pw" 0 (lambda (s p) (gc) (display "ST" p))))
       (st (make-struct vt 0 'val))
       (fmt-res (simple-format #f "<~A|~S|~A>" st st 42))
       (chars (string->list "abc\ndef"))
       (sp (make-soft-port
            (vector #f #f #f
                    (lambda ()
                      (gc)
                      (if (null? chars) #f
                          (let ((c (car chars)))
                            (set! chars (cdr chars))
                            c)))
                    #f)
            "r"))
       (l1 (%read-line sp))
       (buf (string-copy "_____"))
       (r2 (%read-delimited! "\n" buf #t sp 1 4)))
  (write (list 'gc-format-rdelim fmt-res l1 r2 buf)))
(newline)
