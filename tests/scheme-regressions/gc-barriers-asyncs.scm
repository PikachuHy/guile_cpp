(use-modules (ice-9 regex) (ice-9 weak-vector))

(define (catch-key thunk)
  (catch #t
    (lambda () (list 'ok (thunk)))
    (lambda (key . args) (list 'err key))))

;; 1. Minor GC inside JIT invoked from run-asyncs (C++ caller stack holding GEN_YOUNG list)
(define (jit-alloc-storm n)
  (let loop ((i 0) (acc '()))
    (if (< i n)
        (loop (+ i 1) (cons i (cons i '())))
        (car acc))))
(let loop ((i 0))
  (if (< i 600) (begin (jit-alloc-storm 10) (loop (+ i 1)))))
(let* ((a1 (async (lambda () (jit-alloc-storm 4000))))
       (a2 (async (lambda () (jit-alloc-storm 4000))))
       (lst (list a1 a2)))
  (async-mark a1)
  (async-mark a2)
  (run-asyncs lst)
  (write (list 'run-asyncs-jit-gc 'ok))
  (newline))

;; 2. make-shared-substring vs GC string compaction (no heap-buffer-overflow)
(let* ((big (string-append (make-string 4096 #\a) "HELLO_WORLD" (make-string 4096 #\b)))
       (sub (make-shared-substring big 4096 4107)))
  (set! big #f)
  (let loop ((i 0) (last sub))
    (if (< i 20)
        (begin
          (gc)
          (loop (+ i 1) (make-shared-substring sub 0 11)))
        (begin
          (write (list 'shared-sub-compact last))
          (newline)))))

;; 3. program-arguments & read-options keywords survive minor GC
(set-program-arguments (list (string-copy "prog") (string-copy "arg1")))
(read-set! keywords 'prefix)
(jit-alloc-storm 8000)
(write (list 'minor-roots (program-arguments) (cadr (memq 'keywords (read-options)))))
(newline)
(read-set! keywords #f)

;; 4. dynamic-wind re-entry with GC stress (target_path.sync)
(let ((saved #f) (events '()) (first #t))
  (dynamic-wind
    (lambda () (set! events (cons 'in1 events)) (gc))
    (lambda ()
      (dynamic-wind
        (lambda () (set! events (cons 'in2 events)) (gc))
        (lambda ()
          (call/cc (lambda (k) (set! saved k)))
          (set! events (cons 'body events)))
        (lambda () (set! events (cons 'out2 events)) (gc))))
    (lambda () (set! events (cons 'out1 events)) (gc)))
  (if first
      (begin
        (set! first #f)
        (saved #t)))
  (write (list 'dw-sync (reverse events)))
  (newline))

;; 5. call-with-new-thread SchemeThrow rooting across dynamic-wind GC
(let ((th (call-with-new-thread
           (lambda ()
             (dynamic-wind
               (lambda () #t)
               (lambda () (throw 'my-key (string-copy "payload-msg") (list 1 2 3)))
               (lambda () (gc) (jit-alloc-storm 3000))))
           (lambda (k msg lst)
             (list k msg lst)))))
  (write (list 'thread-throw-root (join-thread th)))
  (newline))

;; 6. dynamic-link error without double dlerror() SEGV
(write (list 'dynamic-link-err
             (car (catch-key (lambda () (dynamic-link "/nonexistent/guile_cpp_no_such_lib.so"))))))
(newline)

;; 7. regexp-exec match vector write barrier under GC storm
(let ((rx (make-regexp "(foo)([0-9]+)")))
  (let loop ((i 0) (ok #t))
    (if (< i 50)
        (let ((m (regexp-exec rx (string-append "xxfoo" (number->string i) "yy"))))
          (jit-alloc-storm 200)
          (loop (+ i 1) (and ok (string=? (match:substring m 1) "foo"))))
        (begin
          (write (list 'regex-wb ok))
          (newline)))))

;; 8. Circular weak-key-alist-vector bucket does not hang GC
(let ((wv (make-weak-key-alist-vector 2)))
  (define (install-cyc!)
    (let ((c (list (cons (list 'dead) 'val))))
      (set-cdr! c c)
      (vector-set! wv 0 c)))
  (install-cyc!)
  (let scrub ((n 64)) (if (> n 0) (scrub (- n 1))))
  (gc)
  (gc)
  (write (list 'weak-cyc-gc (or (null? (vector-ref wv 0)) (pair? (vector-ref wv 0)))))
  (newline))

;; 9. Cross-thread system-async-mark targeting parent delivered on child exit
(let ((parent (current-thread))
      (ran #f))
  (let ((child (call-with-new-thread
                (lambda ()
                  (system-async-mark (lambda () (set! ran #t)) parent)
                  'child-ok))))
    (write (list 'cross-thread-async (join-thread child) ran))
    (newline)))

;; 10. unlock-mutex & wait-condition-variable reject non-owner thread
(let ((m (make-mutex))
      (cv (make-condition-variable)))
  (lock-mutex m)
  (let ((th (call-with-new-thread
             (lambda ()
               (list (car (catch-key (lambda () (unlock-mutex m))))
                     (car (catch-key (lambda () (wait-condition-variable cv m (cons (+ (current-time) 1) 0))))))))))
    (let ((res (join-thread th)))
      (unlock-mutex m)
      (write (list 'mutex-owner-check res (mutex-locked? m)))
      (newline))))

;; 11. hashq-remove! on module obarray invalidates cached fast builtin
(let ((m (make-module 31 (list (resolve-interface '(guile))))))
  (eval '(begin
           (define (+ a b) (* a b))
           (define (f x) (+ x 3)))
        m)
  (let ((r1 (eval '(f 4) m)))
    (hashq-remove! (module-obarray m) '+)
    (let ((r2 (eval '(f 4) m)))
      (write (list 'hashq-remove-mod r1 r2))
      (newline))))
