;; Review R79: src/eval.cpp & src/bytecode/bc_vm_loop.cpp
;; 1. Escaping via call/cc out of catch pre-unwind, lazy-catch, or with-throw-handler
;;    after a throw across a C++ callback (e.g. hashx-ref) must clear pending_throw_frames
;;    so subsequent (make-stack #t) calls are not polluted by dead frames!
;; 2. Normal lazy-catch unwinding an inner with-throw-handler must still preserve
;;    the throw stack for the lazy-catch handler.

(define (boom-hash-r79 k n) (throw 'r79-boom 'payload))

(define (stack-has-proc? proc)
  (let* ((st (make-stack #t))
         (n (if (stack? st) (stack-length st) 0)))
    (let loop ((i 0))
      (cond ((>= i n) #f)
            ((eq? (frame-procedure (stack-ref st i)) proc) #t)
            (else (loop (+ i 1)))))))

;; 1. call/cc escape out of catch pre-unwind handler
(let ((r1 (call-with-current-continuation
           (lambda (esc)
             (catch 'r79-boom
               (lambda () (hashx-ref boom-hash-r79 assoc (make-hash-table 7) 'k))
               (lambda (k . a) 'never)
               (lambda (k . a) (esc 'pre-unwind-esc)))))))
  (let ((leaked1 (stack-has-proc? boom-hash-r79)))
    ;; 2. call/cc escape out of lazy-catch handler
    (let ((r2 (call-with-current-continuation
               (lambda (esc)
                 (lazy-catch 'r79-boom
                   (lambda () (hashx-ref boom-hash-r79 assoc (make-hash-table 7) 'k))
                   (lambda (k . a) (esc 'lazy-esc)))))))
      (let ((leaked2 (stack-has-proc? boom-hash-r79)))
        ;; 3. call/cc escape out of with-throw-handler
        (let ((r3 (call-with-current-continuation
                   (lambda (esc)
                     (with-throw-handler 'r79-boom
                       (lambda () (hashx-ref boom-hash-r79 assoc (make-hash-table 7) 'k))
                       (lambda (k . a) (esc 'wth-esc)))))))
          (let ((leaked3 (stack-has-proc? boom-hash-r79)))
            ;; 4. Normal lazy-catch with inner with-throw-handler still sees boom-hash-r79!
            (let ((seen-in-lazy #f)
                  (wth-ran #f))
              (catch 'r79-boom
                (lambda ()
                  (lazy-catch 'r79-boom
                    (lambda ()
                      (with-throw-handler 'r79-boom
                        (lambda () (hashx-ref boom-hash-r79 assoc (make-hash-table 7) 'k))
                        (lambda (k . a) (set! wth-ran #t))))
                    (lambda (k . a)
                      (set! seen-in-lazy (stack-has-proc? boom-hash-r79)))))
                (lambda (k . a) 'caught))
              (write (list 'pending-throw-frames
                           r1 leaked1 r2 leaked2 r3 leaked3
                           wth-ran seen-in-lazy (stack-has-proc? boom-hash-r79)))
              (newline))))))))
