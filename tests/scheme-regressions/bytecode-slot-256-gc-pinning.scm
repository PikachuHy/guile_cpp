;; Reproduces: OP_CLEAR_LOCALS uint8_t start-slot limit pinning dead temporaries
;;             across GC when local slot >= 256 (src/bytecode.cpp:1450, 1480, 1614, 1702)
;;
;; OP_CLEAR_LOCALS encodes its start_slot in an 8-bit A operand (0..255).
;; When saved_slot > 255, the compiler skips emitting OP_CLEAR_LOCALS altogether,
;; leaving dead inner `let` bindings alive in BytecodeEngine::stack and preventing
;; GC / guardians from reclaiming unreachable objects before the outer function exits.

(define (check-let-reclaimed n-outer-locals)
  (let* ((pad-bindings
          (let lp ((i 0) (acc '()))
            (if (= i n-outer-locals)
                (reverse acc)
                (lp (+ i 1)
                    (cons (list (string->symbol (string-append "pad" (number->string i))) i)
                          acc)))))
         (fn (eval `(lambda ()
                      (let ,pad-bindings
                        (let ((g (make-guardian)))
                          ;; Non-tail inner let: `temp` dies as soon as this let finishes
                          (let ((temp (cons 'dead 'pair)))
                            (g temp)
                            'exited-inner-let)
                          (gc)
                          (pair? (g)))))
                   (interaction-environment))))
    (fn) ;; call 1: warm up / trigger bytecode compilation
    (fn))) ;; call 2: execute compiled bytecode

(write (list (check-let-reclaimed 10)
             (check-let-reclaimed 260)))
(newline)
