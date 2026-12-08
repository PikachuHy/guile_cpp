;; Campaign 2 Audit (G1-G18): Reader, Printer, Properties, Options, VM, CLI

(use-modules (oop goops))

(define (catch-key thunk)
  (catch #t
    (lambda () (list 'ok (thunk)))
    (lambda (k . args) (list 'err k))))

;; G1: Declining #|, #;, #! read-hash-extend hooks at list end & dotted tail
(read-hash-extend #\| (lambda (ch port) (if #f #f)))
(read-hash-extend #\; (lambda (ch port) (if #f #f)))
(define g1-res
  (let ((r1 (call-with-input-string "(1 #| trailing |#)" read))
        (r2 (call-with-input-string "(1 #; 2)" read))
        (r3 (call-with-input-string "(1 . 2 #| end |#)" read))
        (r4 (call-with-input-string "(1 #| mid |# . #; skip 2 #; tail)" read)))
    (read-hash-extend #\| #f)
    (read-hash-extend #\; #f)
    (list r1 r2 r3 r4)))

;; G2: Format-string injection in read_error & LONG_MAX line overflow
(define g2-res
  (list
    (catch 'read-error
      (lambda () (call-with-input-string "#x~a" read))
      (lambda (k subr msg args data)
        (string? (call-with-output-string (lambda (p) (display-error #f p subr msg args data))))))
    (catch 'read-error
      (lambda ()
        (let ((p (open-input-string ")")))
          (set-port-filename! p "test~a~s.scm")
          (read p)))
      (lambda (k subr msg args data)
        (string? (call-with-output-string (lambda (p) (display-error #f p subr msg args data))))))
    (catch 'read-error
      (lambda ()
        (let ((p (open-input-string ")")))
          (set-port-line! p 9223372036854775807)
          (read p)))
      (lambda (k subr msg args data)
        (let ((s (call-with-output-string (lambda (p) (display-error #f p subr msg args data)))))
          (and (string? s) (not (string-index s #\-))))))))

;; G3: 64-bit source positions (> 2^31-1 must not wrap negative)
(define g3-res
  (let ((orig (read-options)))
    (read-enable 'positions)
    (let* ((p (open-input-string "(a b)"))
           (_1 (set-port-line! p 2147483648))
           (_2 (set-port-column! p 2147483650))
           (form (read p))
           (props (source-properties form)))
      (read-options orig)
      (list (assq-ref props 'line) (assq-ref props 'column)))))

;; G4: Invalid #spam(1 2 3) must not consume list or run read-hash hooks
(define g4-res
  (let* ((p (open-input-string "#spam(1 2 3) next"))
         (e1 (catch-key (lambda () (read p))))
         (rem (read p))
         (ran #f))
    (read-hash-extend #\Z (lambda (c port) (set! ran #t) 1))
    (catch #t (lambda () (call-with-input-string "#spam(#Z)" read)) (lambda _ #f))
    (read-hash-extend #\Z #f)
    (list e1 rem ran)))

;; G5: #1 'foo must raise read-error (not produce #(quote foo))
(define g5-res
  (list
    (catch-key (lambda () (call-with-input-string "#1 'foo" read)))
    (catch-key (lambda () (call-with-input-string "#1 '(1 2)" read)))
    (equal? (call-with-input-string "#1(10 20)" read) #(10 20))))

;; G8: Dotted pair tail rooted across soft-port " . " GC callback
(define g8-res
  (let* ((cell (cons 1 (string-copy "ephemeral")))
         (out '())
         (sp (make-soft-port
               (vector (lambda (c) (set! out (cons (string c) out)))
                       (lambda (s)
                         (set! out (cons s out))
                         (if (string=? s " . ")
                             (begin (set-cdr! cell #f) (gc))))
                       (lambda () #f) #f #f)
               "w")))
    (write cell sp)
    (apply string-append (reverse out))))

;; G9: Per-(port, display_mode) active print set: GOOPS write -> display & soft-port object->string
(define-class <g9-box> ())
(define-method (display (x <g9-box>) port) (display "<g9-box>" port))
(define-method (write (x <g9-box>) port) (display x port))
(define g9-res
  (let* ((s1 (object->string (make <g9-box>)))
         (x (list 1 2))
         (logged #f)
         (sp (make-soft-port
               (vector (lambda (c) #f)
                       (lambda (s) (if (not logged) (set! logged (object->string x))))
                       (lambda () #f) #f #f)
               "w")))
    (write x sp)
    (list s1 logged)))

;; G10: truncated-print on 30-level shared DAG finishes instantly within width budget
(define g10-res
  (let loop ((n 30) (x '(a)))
    (if (= n 0)
        (let ((s (call-with-output-string
                   (lambda (p) (truncated-print x #:port p #:width 20)))))
          (list (string-length s) (substring s 17 20)))
        (loop (- n 1) (cons x x)))))

;; G11: procedure-source unmemoize handles cyclic quoted datums, shared DAGs, and >256-form bodies
(define g11-res
  (let* ((c (cons 1 2))
         (f-cyc (eval (list 'lambda '() (list 'quote c)) (interaction-environment)))
         (_ (begin (set-car! c c) (set-cdr! c c)))
         (src-cyc (procedure-source f-cyc))
         (dag (let loop ((n 35) (x '(a))) (if (= n 0) x (loop (- n 1) (cons x x)))))
         (f-dag (eval (list 'lambda '() (list 'quote dag)) (interaction-environment)))
         (src-dag (procedure-source f-dag))
         (exprs (append (make-list 260 1) '((begin 42))))
         (f-long (eval (cons 'lambda (cons '() exprs)) (interaction-environment)))
         (src-long (procedure-source f-long))
         (last-form (car (last-pair src-long))))
    (list (eq? (car src-cyc) 'lambda)
          (eq? (caaddr src-cyc) 'quote)
          (eq? (car src-dag) 'lambda)
          (eq? (car last-form) 'begin)
          (cadr last-form))))

;; G12 & G13: quote-keywordish-symbols 'always / invalid arg, negative debug/eval options
(define g12-13-res
  (let ((orig-r (read-options))
        (orig-p (print-options)))
    (read-set! keywords #f)
    (print-set! quote-keywordish-symbols 'always)
    (let* ((s-pre (object->string (string->symbol ":foo")))
           (s-post (object->string (string->symbol "bar:")))
           (e-bad (catch-key (lambda () (print-set! quote-keywordish-symbols 'bogus))))
           (e-neg1 (catch-key (lambda () (debug-set! depth -1))))
           (e-neg2 (catch-key (lambda () (debug-set! stack -5))))
           (e-neg3 (catch-key (lambda () (eval-set! stack -1)))))
      (read-options orig-r)
      (print-options orig-p)
      (list s-pre s-post e-bad e-neg1 e-neg2 e-neg3))))

(write (list g1-res g2-res g3-res g4-res g5-res g8-res g9-res g10-res g11-res g12-13-res))
(newline)
