;; Review R108: Mutating subrs misclassified as pure jit_leaf (mutates = false)
;; gensym (and c-clear-registered-modules) mutate global state; marking them
;; mutates=false lets pure JIT callers replay them on bailout, skipping gensym
;; sequence numbers (both 0-arg and 1-arg forms, and across tail calls).

(define (jit-gensym-prefix-bail x)
  (let ((g (gensym "r108-")))
    (list g (+ 1 x))))

(define (jit-gensym-default-bail x)
  (let ((g (gensym)))
    (list g (+ 1 x))))

;; Warm up both functions into JIT
(let loop ((i 0))
  (if (< i 300)
      (begin
        (jit-gensym-prefix-bail 1)
        (jit-gensym-default-bail 1)
        (loop (+ i 1)))))

(define big (expt 2 100))

(define (gs-num s prefix-len)
  (string->number (substring (symbol->string s) prefix-len)))

;; 1-arg gensym delta must be exactly (1 1)
(define g0 (gensym "r108-"))
(define g1 (car (jit-gensym-prefix-bail big)))
(define g2 (gensym "r108-"))
(define deltas-prefix (list (- (gs-num g1 5) (gs-num g0 5))
                            (- (gs-num g2 5) (gs-num g1 5))))

;; 0-arg gensym delta must also be exactly (1 1)
(define d0 (gensym))
(define d1 (car (jit-gensym-default-bail big)))
(define d2 (gensym))
(define deltas-default (list (- (gs-num d1 2) (gs-num d0 2))
                             (- (gs-num d2 2) (gs-num d1 2))))

(write (list deltas-prefix deltas-default))
(newline)
