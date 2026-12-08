;; Audit Round 5 regression: throwing SchemeThrow after a nested call reallocates
;; eng.stack (ensure_stack) must reload `stk` on catch entry (no heap-use-after-free!).

(define (deep-throw n)
  (if (= n 0)
      (throw 'boom 42)
      (+ 1 (deep-throw (- n 1)))))

(define (run-nested-throw)
  (catch 'boom
    (lambda ()
      ;; Force nested C++ VM activation (via apply/eval) that grows eng.stack and throws
      (eval '(deep-throw 1800) (interaction-environment)))
    (lambda (k v) (list k v))))

(write (run-nested-throw))
(newline)
