;; Review Round 40: array literal unknown tag read-error, %search-load-path %load-extensions order,
;; simple-format arg validation order, soft-port peek-char GC safety

(define (err-info thunk)
  (catch #t
    (lambda () (thunk) 'ok)
    (lambda (k subr msg margs data)
      (list k subr margs data))))

;; 1. Unknown array literal type tag must throw read-error (not misc-error from make-typed-array)
(write (list 'array-tag-read-error
             (car (err-info (lambda () (call-with-input-string "#2bogus((1 2))" read))))
             (car (err-info (lambda () (call-with-input-string "#0bogus(1)" read))))))
(newline)

;; 2. %search-load-path must respect %load-extensions order (".scm" before "")
(let* ((dir (string-append "/tmp/guile_r40_" (number->string (getpid))))
       (f-bare (string-append dir "/mod"))
       (f-scm (string-append dir "/mod.scm"))
       (saved-lp %load-path)
       (saved-ex %load-extensions))
  (mkdir dir)
  (call-with-output-file f-bare (lambda (p) (display "1\n" p)))
  (call-with-output-file f-scm (lambda (p) (display "2\n" p)))
  (set! %load-path (list dir))
  (set! %load-extensions '(".scm" ""))
  (let ((found1 (%search-load-path "mod")))
    (set! %load-extensions '("" ".scm"))
    (let ((found2 (%search-load-path "mod")))
      (set! %load-path saved-lp)
      (set! %load-extensions saved-ex)
      (delete-file f-bare)
      (delete-file f-scm)
      (rmdir dir)
      (write (list 'load-ext-order
                   (string=? found1 f-scm)
                   (string=? found2 f-bare))))))
(newline)

;; 3. simple-format must validate arg 1 before arg 2
(let ((e (err-info (lambda () (simple-format 'bad-port 'bad-fmt)))))
  (write (list 'simple-format-order (car e) (cadr e) (car (caddr e)))))
(newline)

;; 4. peek-char on GC-triggering soft port preserves line/column & char
(let* ((chars (list #\a #\b))
       (sp (make-soft-port
            (vector #f #f #f
                    (lambda ()
                      (gc)
                      (if (null? chars) #f
                          (let ((c (car chars)))
                            (set! chars (cdr chars))
                            c)))
                    #f)
            "r")))
  (let* ((p1 (peek-char sp))
         (c1 (port-column sp))
         (r1 (read-char sp))
         (c2 (port-column sp)))
    (close-port sp)
    (write (list 'soft-peek-gc p1 c1 r1 c2))))
(newline)
