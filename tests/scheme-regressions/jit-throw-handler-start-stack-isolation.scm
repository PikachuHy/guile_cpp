;; Regression: pending JIT throw frames must respect nested `start-stack`
;; boundaries inside pre-unwind handlers (`with-throw-handler` / `lazy-catch`)
;; rather than leaking outer throwing JIT frames into a fresh inner stack.

(define (jit-ping n)
  (if (= n 0)
      (/ 1 0)
      (+ 1 (jit-pong (- n 1)))))

(define (jit-pong n)
  (+ 1 (jit-ping n)))

;; Warm up past JIT threshold BEFORE enabling debug mode
(let warm ((i 0))
  (if (< i 80)
      (begin
        (catch #t (lambda () (jit-ping 4)) (lambda args #f))
        (warm (+ i 1)))))

(debug-enable 'debug)

(define (inner-probe x)
  (let ((st (make-stack #t)))
    (cons (+ x 1) st)))

(define (stack-contains-proc? st target)
  (let lp ((i 0))
    (if (>= i (stack-length st))
        #f
        (if (eq? (frame-procedure (stack-ref st i)) target)
            #t
            (lp (+ i 1))))))

(define res
  (catch 'done
    (lambda ()
      (with-throw-handler #t
        (lambda () (jit-ping 4))
        (lambda (k . args)
          (let* ((outer-st (make-stack #t))
                 (fresh-st (cdr (start-stack 'fresh-cut (inner-probe 10)))))
            (throw 'done
                   (list (stack-contains-proc? outer-st jit-ping)
                         (stack-contains-proc? fresh-st jit-ping)
                         (stack-contains-proc? fresh-st jit-pong)))))))
    (lambda (k val) val)))

(write res)
(newline)
