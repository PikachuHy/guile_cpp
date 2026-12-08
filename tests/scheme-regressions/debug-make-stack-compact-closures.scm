;; Reproduces: Missing Bytecode/JIT stack frames in (make-stack #t) after enabling
;;             debug mode on already-compiled closures (src/eval.cpp:3560, 3988)
;;
;; When closures are created inside a compiled function before `(debug-enable 'debug)`
;; is turned on (e.g. standard library or already-warmed user functions in a REPL),
;; they are allocated as `CompactClosure`s (or carry `inline_upvals`).
;; Later enabling `(debug-enable 'debug)` still skips CEK (`!cl->is_compact()`),
;; while `(make-stack #t)` (`src/eval.cpp:3988`) only walks CEK `current_cont`
;; and ignores `BytecodeEngine::frames` — collapsing a 4-deep call chain to 1 frame
;; (whereas GNU Guile 1.8.8 returns 10 frames).

(define (leaf-capture) (make-stack #t))

(define (make-chain)
  (let ((bias 0))
    (let* ((m3 (lambda (x) (+ bias (let ((s (leaf-capture)))
                                     (if (stack? s) (stack-length s) -1)))))
           (m2 (lambda (x) (+ bias (m3 x))))
           (m1 (lambda (x) (+ bias (m2 x)))))
      m1)))

(make-chain)
(define chain-fn (make-chain)) ;; compiled into CompactClosures before debug-enable

(debug-enable 'debug)
(write (>= (chain-fn 1) 4))
(newline)
