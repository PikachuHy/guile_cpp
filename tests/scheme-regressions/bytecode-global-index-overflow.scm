;; Reproduces: FnCompiler::add_global uint16_t silent wraparound (src/bytecode.cpp:248)
;;
;; When a procedure references > 65,535 distinct global variables, add_global()
;; casts bc->global_syms.size() to uint16_t without overflow checking.
;; Global #65536 silently wraps to index 0 (g0):
;;   1. Reading g65536 returns g0's value instead of g65536's value!
;;   2. (set! g65536 ...) mutates g0 while leaving g65536 unchanged!

(define g0 'slot-0-intact)
(define g65536 'expected-65536)

(define all-syms
  (let lp ((i 0) (acc '()))
    (if (> i 65536)
        (reverse acc)
        (let ((s (string->symbol (string-append "g" (number->string i)))))
          (if (and (> i 0) (< i 65536))
              (module-define! (current-module) s 0))
          (lp (+ i 1) (cons s acc))))))

;; Reader thunk: (lambda () (begin g0 g1 ... g65535 g65536))
(define read-65536
  (eval (list 'lambda '() (cons 'begin all-syms))
        (interaction-environment)))

;; Writer thunk: references g0..g65535, then (set! g65536 'mutated-65536)
(define write-65536
  (eval (list 'lambda '()
              (cons 'begin
                    (let lp ((p all-syms) (acc '()))
                      (if (null? (cdr p))
                          (reverse (cons '(set! g65536 'mutated-65536) acc))
                          (lp (cdr p) (cons (car p) acc))))))
        (interaction-environment)))

;; Call 1 runs in CEK; Call 2 compiles to bytecode and triggers uint16_t wraparound
(define r1 (read-65536))
(define r2 (read-65536))

(write-65536) ;; warm up (CEK)
;; Reset globals before compiled bytecode run
(set! g0 'slot-0-intact)
(set! g65536 'expected-65536)
(write-65536) ;; compiled bytecode: corrupts g0 instead of setting g65536!

(write (list r1 r2 g0 g65536))
(newline)
