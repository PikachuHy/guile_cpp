;; R49: posix.cpp copy-file directory clobber, stat:type mode truncation, utime 2-arg default modtime

(use-modules (ice-9 rdelim))

(define (catch-err thunk)
  (catch #t
    (lambda () (list 'ok (thunk) #f))
    (lambda (key . args)
      (list 'err key (and (pair? args) (car args))))))

;; 1. copy-file with a directory source must fail with EISDIR BEFORE opening/truncating dst!
(let ((dst "r49-keep.txt"))
  (call-with-output-file dst (lambda (p) (display "precious-data" p)))
  (let* ((err (catch-err (lambda () (copy-file "/tmp" dst))))
         (after (call-with-input-file dst (lambda (p) (read-line p)))))
    (delete-file dst)
    (write (list 'copy-file-dir err (equal? after "precious-data")))
    (newline)))

;; 2. utime with 2 args (pathname actime) must default modtime to current-time (not actime),
;;    and 3 args sets both explicitly
(let ((f "r49-utime.txt"))
  (call-with-output-file f (lambda (p) (display "x" p)))
  (let ((before (current-time)))
    (utime f 1000000)
    (let* ((st1 (stat f))
           (at1 (stat:atime st1))
           (mt1 (stat:mtime st1)))
      (utime f 1000000 2000000)
      (let* ((st2 (stat f))
             (at2 (stat:atime st2))
             (mt2 (stat:mtime st2)))
        (delete-file f)
        (write (list 'utime-defaults
                     (= at1 1000000)
                     (>= mt1 (- before 2))
                     (= at2 1000000)
                     (= mt2 2000000)))
        (newline)))))
