;; Review R76: src/bytecode/bc_runtime.cpp & bc_internal.hpp
;; extract_outer_env_bindings malformed-env SIGSEGV & cyclic-env hang,
;; top_level_eval_closure cycle hang, bytecode_compile_closure/top_expr outer cell
;; GC syncing, JIT_DEOPT dslots.sync(), and bc_frame_args_list/live_env GC rooting

(define (err-key thunk)
  (catch #t (lambda () (list 'ok (thunk))) (lambda (k . a) (list 'err k))))

;; 1. Malformed lexical env with dotted rest formal & too-short vals list
;;    Previously `cdr(SCM_EOL)` SIGSEGV in extract_outer_env_bindings!
(let ((r1 (err-key (lambda () (local-eval '(+ 1 2) '(((a b . rest) . (1)))))))
      (r2 (err-key (lambda () (local-eval 'a '(((a b . rest) . (1)))))))
      (r3 (err-key (lambda () (local-eval 'rest '(((a b . rest) . (1))))))))
  ;; 2. Cyclic lexical env & cyclic vars list in local-eval
  (let ((cyc-env (list (cons '(x) '(42))))
        (cyc-vars (list 'x 'y)))
    (set-cdr! cyc-env cyc-env)
    (set-cdr! (cdr cyc-vars) cyc-vars)
    (let ((c1 (local-eval '(+ x 1) cyc-env))
          (c2 (local-eval '(+ x 2) (list (cons cyc-vars '(10 20))))))
      (write (list 'local-eval-env r1 r2 r3 c1 c2))
      (newline))))

;; 3. Stack frame capture with multiple arguments & rest args under GC zeal
;;    (exercises bc_frame_live_env / bc_frame_args_list / bytecode_append_stack_frames rooting)
(define (r76-capture a b c . rest)
  (let* ((st (make-stack #t))
         (fr (stack-ref st 0)))
    (list (stack? st) (frame-arguments fr))))

(let ((res (r76-capture 1 2 3 4 5)))
  (write (list 'frame-args-gc res))
  (newline))
