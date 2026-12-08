;; R85: Exceptions and continuations escaping from dynamic-wind after-thunks
;; during lazy-catch unwinding, and continuations escaping from outer
;; with-throw-handler callbacks across C++ boundaries (soft-port).

;; 1. Throw from dynamic-wind after-thunk during lazy-catch unwinding must be
;; caught by enclosing catch in the same bytecode VM activation.
(define r1
  (catch 'after-err
    (lambda ()
      (lazy-catch 'inner-err
        (lambda ()
          (dynamic-wind
            (lambda () #f)
            (lambda () (throw 'inner-err))
            (lambda () (throw 'after-err))))
        (lambda (k . a) 'wrong-lazy-handler)))
    (lambda (k . a) 'caught-after-err)))

;; 2. Same-depth call/cc escape from dynamic-wind after-thunk during lazy-catch
;; unwinding must resume the continuation cleanly (not abort with uncaught C++ ContinuationEscape).
(define r2
  (call/cc
    (lambda (escape)
      (lazy-catch 'inner-err
        (lambda ()
          (dynamic-wind
            (lambda () #f)
            (lambda () (throw 'inner-err))
            (lambda () (escape 'escaped-from-lazy-after))))
        (lambda (k . a) 'wrong-lazy-handler)))))

;; 3. Same-depth call/cc escape from outer with-throw-handler across a C++ soft-port
;; callback must resume the inner continuation cleanly (not abort with uncaught ContinuationEscape).
(define esc #f)
(define r3
  (let ((sp (make-soft-port
              (vector
                (lambda (c) #f)
                (lambda (s)
                  (let ((r (call/cc (lambda (c) (set! esc c) (throw 'boom)))))
                    r))
                (lambda () #f)
                #f
                (lambda () #f))
              "w")))
    (with-throw-handler 'boom
      (lambda () (display "hi" sp) 'soft-done)
      (lambda (k . a) (esc 'escaped-soft)))))

;; 4. Nested throw from after-thunk caught by another lazy-catch + outer catch.
(define log '())
(define r4
  (catch 'after2
    (lambda ()
      (lazy-catch 'after1
        (lambda ()
          (lazy-catch 'orig
            (lambda ()
              (dynamic-wind
                (lambda () (set! log (cons 'in log)))
                (lambda () (throw 'orig))
                (lambda ()
                  (set! log (cons 'out log))
                  (throw 'after1))))
            (lambda (k . a) (set! log (cons 'bad-orig log)))))
        (lambda (k . a)
          (set! log (cons 'saw-after1 log))
          (throw 'after2))))
    (lambda (k . a) (list 'caught-after2 (reverse log)))))

(write (list r1 r2 r3 r4))
(newline)
