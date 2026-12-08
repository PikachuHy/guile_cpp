;; Round 99: Pure (se=0) JIT functions running under catch pre-unwind-handler,
;; with-throw-handler, or lazy-catch must bail out to Bytecode VM just like
;; side-effecting JIT functions so frame-arguments and stack state match --no-jit.

(define (collect-frame-args st target)
  (if (not st)
      #f
      (let ((n (stack-length st)))
        (let lp ((i 0) (acc '()))
          (if (>= i n)
              (reverse acc)
              (let* ((f (stack-ref st i))
                     (p (and (frame-procedure? f) (frame-procedure f))))
                (lp (+ i 1)
                    (if (and p (eq? (procedure-name p) target))
                        (cons (frame-arguments f) acc)
                        acc))))))))

;; Pure (se=0) self-recursive function calling SubrDirect (substring)
(define (r99-rec-sub n s i)
  (if (= n 0)
      (string-length (substring s 0 i))
      (+ 1 (r99-rec-sub (- n 1) s i))))

;; Pure (se=0) self-recursive function calling SubrDirect (list-ref)
(define (r99-rec-lr n lst k)
  (if (= n 0)
      (list-ref lst k)
      (+ 1 (r99-rec-lr (- n 1) lst k))))

;; Warm up into pure ARM64 JIT (se=0)
(let loop ((i 0))
  (if (< i 200)
      (begin
        (r99-rec-sub 2 "abc" 2)
        (r99-rec-lr 2 '(10 20 30) 1)
        (loop (+ i 1)))))

;; 1. catch pre-unwind-handler
(define c1-args #f)
(catch #t
  (lambda () (r99-rec-sub 3 "abc" 99))
  (lambda args 'caught)
  (lambda args
    (set! c1-args (collect-frame-args (make-stack #t) 'r99-rec-sub))))

;; 2. with-throw-handler
(define c2-args #f)
(catch #t
  (lambda ()
    (with-throw-handler #t
      (lambda () (r99-rec-lr 3 '(10 20) 99))
      (lambda args
        (set! c2-args (collect-frame-args (make-stack #t) 'r99-rec-lr)))))
  (lambda args 'caught))

;; 3. lazy-catch
(define c3-args #f)
(catch #t
  (lambda ()
    (lazy-catch #t
      (lambda () (r99-rec-sub 2 "xy" 99))
      (lambda args
        (set! c3-args (collect-frame-args (make-stack #t) 'r99-rec-sub))
        (apply throw args))))
  (lambda args 'caught))

;; 4. Verify pure JIT still runs normally after handlers exit
(define c4-ok (list (r99-rec-sub 3 "abcdef" 4) (r99-rec-lr 3 '(10 20 30) 2)))

(write (list c1-args c2-args c3-args c4-ok))
(newline)
