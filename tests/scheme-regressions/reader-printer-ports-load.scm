(use-modules (oop goops) (ice-9 rdelim) (ice-9 rw))

(define (assert-eq name got expected)
  (if (not (equal? got expected))
      (begin
        (display "FAIL: ") (display name)
        (display " got=") (write got)
        (display " expected=") (write expected)
        (newline)
        (exit 1))))

(define (assert-err name expected-key thunk)
  (let ((res (catch #t
               (lambda () (cons 'ok (thunk)))
               (lambda (key . args) (cons 'err key)))))
    (if (not (and (eq? (car res) 'err)
                  (or (not expected-key) (eq? (cdr res) expected-key))))
        (begin
          (display "FAIL-ERR: ") (display name)
          (display " got=") (write res)
          (display " expected-key=") (write expected-key)
          (newline)
          (exit 1)))))

;; R141-R145: Reader
(assert-eq "read-char-array-1d" (call-with-input-string "#a(#\\h #\\e)" read) "he")
(assert-err "read-explicit-len-dos" 'misc-error
            (lambda () (call-with-input-string "#1c64:134217728()" read)))
(let ((p (open-input-string "\"\\x\"next")))
  (assert-err "read-bad-hex1" 'read-error (lambda () (read p)))
  (assert-eq "read-bad-hex1-stream" (read p) 'next))
(assert-err "read-bad-hex1-eof" 'read-error
            (lambda () (call-with-input-string "\"\\xZ" read)))
;; Dotted-pair trailing # probe must NOT execute arbitrary read-hash-extend hooks
(let ((ran #f))
  (read-hash-extend #\Z (lambda (c p) (set! ran #t) 1))
  (assert-err "read-dotted-hash-no-hook" 'read-error
              (lambda () (call-with-input-string "(1 . 2 #Z)" read)))
  (assert-eq "read-dotted-hash-ran" ran #f)
  (read-hash-extend #\Z #f))
(assert-err "read-dotted-eof" 'read-error
            (lambda () (call-with-input-string "(1 . 2" read)))
;; Syntax-quote positions
(read-enable 'positions)
(let ((d (call-with-input-string "#`foo" read)))
  (assert-eq "syntax-pos-line" (source-property d 'line) 0)
  (assert-eq "syntax-pos-col" (source-property d 'column) 0))

;; R146-R150: Printer
;; truncated-print budget must survive GOOPS write -> display mode switch & fast path
(define-class <w8-big> () (payload #:init-keyword #:payload #:getter w8-payload))
(define-method (write (obj <w8-big>) port)
  (display "#<w8-big " port)
  (display (w8-payload obj) port)
  (display ">" port))
(let* ((huge (make-string 10000 #\A))
       (obj (make <w8-big> #:payload huge))
       (out (call-with-output-string (lambda (p) (truncated-print obj #:port p #:width 20)))))
  (assert-eq "truncated-print-goops-len" (<= (string-length out) 20) #t))

;; R151-R155: Ports
;; Bidirectional r+ file port: peek-char + write-char must overwrite offset 0, not offset 1!
(let* ((fname "w8-bidir-test.dat")
       (p0 (open-output-file fname)))
  (display "abc" p0)
  (close-port p0)
  (let ((p (open-file fname "r+")))
    (assert-eq "bidir-peek" (peek-char p) #\a)
    (write-char #\X p)
    (close-port p))
  (let* ((p2 (open-input-file fname))
         (got (read-line p2)))
    (close-port p2)
    (delete-file fname)
    (assert-eq "bidir-after-peek-write" got "Xbc")))

;; Reentrant soft-port close-port must not stack-overflow
(let ((sp #f) (calls 0))
  (set! sp (make-soft-port
             (vector (lambda (c) #f)
                     (lambda (s) #f)
                     #f
                     (lambda () #f)
                     (lambda ()
                       (set! calls (+ calls 1))
                       (close-port sp)
                       #t))
             "rw"))
  (assert-eq "soft-reentrant-close" (close-port sp) #t)
  (assert-eq "soft-reentrant-close-once" calls 1))

;; port-filename preserves "" and symbols
(let ((p (open-input-string "abc")))
  (set-port-filename! p "")
  (assert-eq "port-fn-empty" (port-filename p) "")
  (set-port-filename! p 'my-sym)
  (assert-eq "port-fn-sym" (port-filename p) 'my-sym))

;; fdopen access-mode mismatch
(let* ((pr (pipe)) (in (car pr)) (out (cdr pr)))
  (assert-err "fdopen-ro-as-w" 'misc-error (lambda () (fdopen (fileno in) "w")))
  (assert-err "fdopen-wo-as-r" 'misc-error (lambda () (fdopen (fileno out) "r")))
  (close-port in)
  (close-port out))

;; simple-format #f must not leak unclosed temp port into port-for-each
(let ((before 0) (after 0))
  (port-for-each (lambda (p) (set! before (+ before 1))))
  (assert-eq "simple-format-str" (simple-format #f "x=~A" 42) "x=42")
  (port-for-each (lambda (p) (set! after (+ after 1))))
  (assert-eq "simple-format-no-leak" after before))

;; char-ready? on externally closed fdes -> system-error (EBADF), not #t
(let* ((pr (pipe)) (in (car pr)) (out (cdr pr)) (fd (port->fdes in)))
  (close-fdes fd)
  (assert-err "char-ready-closed-fdes" 'system-error (lambda () (char-ready? in)))
  (close-port out))

;; R156-R160: Load & Options
;; primitive-load must not std::terminate when loaded file closes its own fdes!
(let ((fname "w8-load-close.scm"))
  (let ((op (open-output-file fname)))
    (display "(close-fdes (port->fdes (current-load-port)))\n" op)
    (close-port op))
  (catch #t
    (lambda () (primitive-load fname))
    (lambda args #t))
  (delete-file fname))

;; primitive-load current-load-port must be restored before outer dynamic-wind after-thunk on call/cc escape
(define w8-escape #f)
(let ((fname "w8-load-cc.scm")
      (outer-lp (current-load-port))
      (seen-in-after 'unset))
  (let ((op (open-output-file fname)))
    (display "(w8-escape 'escaped)\n" op)
    (close-port op))
  (call-with-current-continuation
    (lambda (k)
      (set! w8-escape k)
      (dynamic-wind
        (lambda () #f)
        (lambda () (primitive-load fname))
        (lambda () (set! seen-in-after (current-load-port))))))
  (delete-file fname)
  (assert-eq "load-cc-after-restored" (eq? seen-in-after outer-lp) #t))

;; search-path upfront validation
(assert-err "search-path-bad-dir-abs" 'wrong-type-arg (lambda () (search-path '(123) "/tmp/foo")))
(assert-err "search-path-nul-dir-abs" 'misc-error
            (lambda () (search-path (list (string #\a #\nul)) "/tmp/foo")))

;; read-options & print-options preserve non-boolean options
(read-set! keywords 'prefix)
(read-options '(positions))
(assert-eq "read-opts-keep-kw" (cadr (memq 'keywords (read-options))) 'prefix)
(read-set! keywords #f)

(print-options '(closures))
(assert-eq "print-opts-keep-kwish" (cadr (memq 'quote-keywordish-symbols (print-options))) 'reader)

;; debug-options 'help includes cheap / maxdepth / stack
(assert-eq "debug-help-cheap" (pair? (assq 'cheap (debug-options-interface 'help))) #t)
(assert-eq "debug-help-stack" (pair? (assq 'stack (debug-options-interface 'help))) #t)

;; evaluator-traps-interface real state + validation
(assert-err "traps-improper" 'wrong-type-arg (lambda () (evaluator-traps-interface '(1 . 2))))
(assert-err "traps-unknown" 'misc-error (lambda () (evaluator-traps-interface '(bogus))))
(evaluator-traps-interface '(traps enter-frame))
(assert-eq "traps-set" (and (memq 'traps (evaluator-traps-interface))
                            (memq 'enter-frame (evaluator-traps-interface)) #t) #t)
(assert-eq "traps-help" (pair? (assq 'traps (evaluator-traps-interface 'help))) #t)
(evaluator-traps-interface '())

(display "PASS\n")
