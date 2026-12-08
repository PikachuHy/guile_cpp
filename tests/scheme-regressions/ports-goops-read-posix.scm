(use-modules (oop goops))

(define (catch-key thunk)
  (catch #t
    (lambda () (list 'ok (thunk)))
    (lambda (key . args) (list 'err key))))

;; 1. fdes->ports under GC pressure
(let* ((p (open-input-file "/dev/null"))
       (fd (fileno p)))
  (let loop ((i 0))
    (if (< i 20)
        (begin
          (fdes->ports fd)
          (gc)
          (loop (+ i 1)))))
  (let ((ps (fdes->ports fd)))
    (write (list 'fdes->ports (pair? ps) (eq? (car ps) p)))
    (newline))
  (close-port p))

;; 2. fdopen on invalid fd (-1) and ttyname error contracts
(let ((closed (open-input-file "/dev/null")))
  (close-port closed)
  (let ((devnull (open-input-file "/dev/null"))
        (sp (open-input-string "abc")))
    (write (list 'fdopen-ttyname
                 (catch-key (lambda () (fdopen -1 "r")))
                 (catch-key (lambda () (ttyname closed)))
                 (ttyname sp)
                 (catch-key (lambda () (ttyname devnull)))))
    (newline)
    (close-port devnull)
    (close-port sp)))

;; 3. GOOPS: %prep-layout! on invalid non-pair slots (no NULL SEGV)
(write (list 'prep-layout-err
             (car (catch-key (lambda () (%prep-layout! (make <class> #:dsupers (list <object>) #:slots '())))))))
(newline)

;; 4. GOOPS: <extended-generic> cache invalidation & find-method
(define-generic g-base)
(define-method (g-base (x <number>)) (+ x 10))
(define g-ext (make-extended-generic g-base))
(define r1 (g-ext 5))
(define-method (g-base (x <integer>)) (+ x 100))
(define r2 (g-ext 5))
(define-method (g-base (x <string>)) (string-append "base:" x))
(define r3 (g-ext "hi"))
(define fm1 (find-method g-base 5))
(define fm2 (find-method g-ext "hi"))
(define fm3 (find-method g-base 'no-match))
(write (list 'goops-ext-find r1 r2 r3
             (and (pair? fm1) (is-a? (car fm1) <method>))
             (and (pair? fm2) (is-a? (car fm2) <method>))
             fm3))
(newline)

;; 5. GOOPS: no-applicable-method returning a list value (not treated as cmethod)
(define-generic g-nometh)
(define-method (no-applicable-method (gf <generic>) args)
  (if (eq? gf g-nometh)
      (list 'fallback-list args)
      (next-method)))
(write (list 'goops-no-app-list (g-nometh 1 2)))
(newline)

;; 6. GOOPS: compute-applicable-methods under GC stress
(define-generic g-gc)
(define-method (g-gc (x <integer>)) x)
(define-method (g-gc (x <real>)) (* x 2))
(let ((orig-cam compute-applicable-methods))
  (let loop ((i 0))
    (if (< i 30)
        (begin
          (gc)
          (compute-applicable-methods g-gc (list i))
          (loop (+ i 1)))))
  (write (list 'goops-cam-gc (length (compute-applicable-methods g-gc '(7)))))
  (newline))

;; 7. Reader: r6rs-hex-escapes and case-insensitive #TRUE/#FALSE
(read-enable 'r6rs-hex-escapes)
(read-enable 'case-insensitive)
(let ((s (with-input-from-string "\"\\x41;\\x20;\\x7a;\"" read))
      (bs (with-input-from-string "(#TRUE #FALSE #True #False)" read)))
  (read-disable 'case-insensitive)
  (read-disable 'r6rs-hex-escapes)
  (write (list 'read-r6rs-bools s bs))
  (newline))

;; 8. POSIX: copy-file multi-chunk round-trip & getpw/getgr 0-arg EOF
(let ((src "copy-src-r1.tmp")
      (dst "copy-dst-r1.tmp")
      (payload (make-string 20000 #\Z)))
  (call-with-output-file src (lambda (p) (display payload p)))
  (copy-file src dst)
  (let ((got (call-with-input-file dst
               (lambda (p)
                 (let loop ((acc '()))
                   (let ((c (read-char p)))
                     (if (eof-object? c)
                         (list->string (reverse acc))
                         (loop (cons c acc)))))))))
    (delete-file src)
    (delete-file dst)
    (write (list 'copy-file (string=? payload got)))
    (newline)))

(let ((pw-eof (let loop ((n 0))
                (let ((e (getpw)))
                  (cond ((not e) #t)
                        ((> n 100000) #f)
                        (else (loop (+ n 1))))))))
  (write (list 'getpw-eof pw-eof))
  (newline))
