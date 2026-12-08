;; Permanent regression suite for the systemic closure fixes (all 11 P0 + P1 bugs):
;; GC weak-alist cycle severing, mod_var_cache minor-GC invalidation, fast_builtin_vars rooting,
;; JIT pure-callee signal bailout from side-effecting caller, indirect CPS tail signal delivery,
;; module-define! shadowing invalidation, top-level & same-depth rewound continuations,
;; list/module/env callback stack-arg UAF, GOOPS slot protection, hashv re-entrancy & bucket cycles,
;; signed int64/float UB fixes, and C-stack / cycle / allocation DoS guards.
(use-modules (oop goops) (ice-9 weak-vector))

(define (catch-key thunk)
  (catch #t thunk (lambda (k . _) k)))

(define (grow-stack n)
  (let ((a 1) (b 2) (c 3) (d 4) (e 5) (f 6) (g 7) (h 8))
    (if (= n 0) (+ a b c d e f g h) (+ 1 (grow-stack (- n 1))))))

;; 1. GC P0-1: Cyclic weak-key alist lollipop ((live . 0) . #<dead-cycle>) severed cleanly
(let ((al (make-weak-key-alist-vector 1))
      (live-k (string-copy "live-key")))
  ;; Build the dead cycle inside a short-lived worker thread so its C stack frame
  ;; exits completely before (gc) even under ASan conservative stack scanning!
  (join-thread
    (call-with-new-thread
      (lambda ()
        (let* ((k1 (string-copy "dead-1"))
               (k2 (string-copy "dead-2"))
               (e1 (cons k1 1))
               (e2 (cons k2 2))
               (c1 (cons e1 #f))
               (c2 (cons e2 c1)))
          (set-cdr! c1 c2)
          (vector-set! al 0 (cons (cons live-k 0) c1))
          #t))))
  ;; Overwrite freed C stack below current SP before GC
  (join-thread (call-with-new-thread (lambda () (apply + (make-list 32 1)))))
  (gc) (gc)
  (let ((bucket (vector-ref al 0)))
    (write (list 'weak-alist-cycle
                 (list? bucket)
                 (length bucket)
                 (car (car bucket))
                 (cdr (car bucket))))
    (newline)))

;; 2. GC P0-2: mod_var_cache invalidated across Minor GC (young-gen VariableObj!)
(let ((m (make-module 31 '()))
      (ok #t))
  (do ((i 0 (+ i 1))) ((= i 200))
    (let ((sym (string->symbol (string-append "mv-cache-" (number->string i)))))
      (module-define! m sym i)
      ;; Allocate young-gen garbage to trigger minor GCs while querying module-variable
      (let ((junk (make-list 128 i)))
        (let ((v (module-variable m sym)))
          (if (not (and (variable? v) (= (variable-ref v) i)))
              (set! ok #f))))))
  (write (list 'mod-var-cache-minor-gc ok))
  (newline))

;; 3. GC P0-3: fast_builtin_vars rooted across module-remove! + (gc) + new defines
(let ((orig-abs abs))
  (let ((m (make-module 31 (list (resolve-interface '(guile))))))
    (module-define! m 'my-abs-copy orig-abs)
    (module-remove! m 'my-abs-copy)
    (gc) (gc)
    (module-define! m 'my-not-abs (lambda (x) (+ x 100)))
    (let ((r (eval '(list (abs -7) (my-not-abs 5)) m)))
      (write (list 'fast-builtin-rooting r))
      (newline))))

;; 4. JIT P0-1: Side-effecting JIT caller tail-calling pure ExternalJit hitting SIGALRM bailout
(define ext-pure-limit 5000000000)
(define (ext-pure-loop n)
  (let lp ((i 0))
    (if (< i ext-pure-limit) (lp (+ i 1)) (+ n 1))))
(define (se-tail-caller v n)
  (vector-set! v 0 (+ (vector-ref v 0) 1))
  (ext-pure-loop n))
(set! ext-pure-limit 2)
(do ((k 0 (+ k 1))) ((= k 25)) (ext-pure-loop 10))
(let ((warm-v (vector 0)))
  (do ((k 0 (+ k 1))) ((= k 25)) (se-tail-caller warm-v 10)))
(set! ext-pure-limit 5000000000)
(let ((cnt-v (vector 0)))
  (let ((r (dynamic-wind
             (lambda ()
               (sigaction SIGALRM (lambda (s) (set! ext-pure-limit 100))))
             (lambda ()
               (alarm 1)
               (se-tail-caller cnt-v 41))
             (lambda ()
               (alarm 0)
               (sigaction SIGALRM #f)))))
    (write (list 'jit-se-tail-ext-sig (vector-ref cnt-v 0) r))
    (newline)))

;; 5. JIT P1-1: Indirect CPS tail-call loop delivers SIGALRM without starvation
(define (cps-spin f n)
  (if (> n 0) (f f (- n 1)) 'finished))
(do ((k 0 (+ k 1))) ((= k 25)) (cps-spin cps-spin 2))
(let ((r (dynamic-wind
           (lambda () (sigaction SIGALRM (lambda (s) (throw 'cps-sig-ok))))
           (lambda ()
             (alarm 1)
             (catch 'cps-sig-ok (lambda () (cps-spin cps-spin 5000000000)) (lambda _ 'caught)))
           (lambda ()
             (alarm 0)
             (sigaction SIGALRM #f)))))
  (write (list 'jit-cps-indirect-sig r))
  (newline))

;; 6. JIT P1-2: module-define! shadowing inherited global invalidates JIT direct calls
(let* ((base-m (make-module 31 (list (resolve-interface '(guile)))))
       (sub-m (make-module 31 (list base-m))))
  (eval '(define (target-fn x) (+ x 1)) base-m)
  (eval '(define (caller-fn x) (target-fn x)) sub-m)
  (let ((before (eval '(let lp ((i 0) (r 0)) (if (< i 30) (lp (+ i 1) (caller-fn 10)) r)) sub-m)))
    (module-define! sub-m 'target-fn (lambda (x) (+ x 200)))
    (let ((after (eval '(caller-fn 10) sub-m)))
      (write (list 'jit-module-shadow-inval before after))
      (newline))))

;; 7. Continuations P0-2: Top-level rewound dynamic-wind before throw (outer_k == #f)
;;    must NOT resume aborted continuation a second time!
(define tl2-k #f)
(define tl2-re #f)
(define tl2-log '())
(let ((res (catch 'tl2-boom
             (lambda ()
               (dynamic-wind
                 (lambda () (if tl2-re (throw 'tl2-boom 'from-before)))
                 (lambda ()
                   (let ((x (call/cc (lambda (k) (set! tl2-k k) 'initial))))
                     (set! tl2-log (cons (list 'body x) tl2-log))
                     x))
                 (lambda () #f)))
             (lambda (k v) (set! tl2-log (cons (list 'handler v) tl2-log)) 'handled))))
  (set! tl2-log (cons (list 'done res) tl2-log)))
(if (not tl2-re)
    (begin (set! tl2-re #t) (tl2-k 'never)))
(write (list 'cont-toplevel-rewound (reverse tl2-log)))
(newline)

;; 8. Continuations P0-3: Same-depth call/cc and escaping c2 inside rewound catch handler across eval-string
(let ((out '()))
  (module-define! (current-module) 'c3-push! (lambda (x) (set! out (cons x out))))
  (eval-string
    "(let ((c3-k #f) (c3-re #f) (c3-c2 #f) (c3-c2-done #f))
       (let ((v (catch 'c3-boom
                  (lambda ()
                    (dynamic-wind
                      (lambda () (if c3-re (throw 'c3-boom 'rewound)))
                      (lambda () (call/cc (lambda (k) (set! c3-k k) 'first)))
                      (lambda () #f)))
                  (lambda (k v)
                    (let ((x (call/cc (lambda (c2) (set! c3-c2 c2) 'in-handler))))
                      (c3-push! (list 'handler-exit x))
                      x)))))
         (c3-push! (list 'after-catch v)))
       (cond ((not c3-re)
              (set! c3-re #t)
              (c3-k 'trigger))
             ((and c3-c2 (not c3-c2-done))
              (set! c3-c2-done #t)
              (c3-c2 'reentered-c2))))")
  (write (list 'cont-rewound-inner-callcc (reverse out)))
  (newline))

;; 9. Runtime P0-1 + P0-2: list.cpp (assv/sloppy-memv/memv/assv-ref) & environments.cpp
;;    with GOOPS eqv? mutating tail + eng.stack reallocation + GC!
(define-class <eqv-mut> ()
  (id #:init-keyword #:id #:getter eqv-mut-id))
(define eqv-mut-target #f)
(define eqv-mut-fired #f)
(define-method (eqv? (a <eqv-mut>) (b <eqv-mut>))
  (if (and eqv-mut-target (not eqv-mut-fired))
      (begin
        (set! eqv-mut-fired #t)
        (grow-stack 80)
        (gc)
        (set-cdr! eqv-mut-target (list (cons b 'mutated-val)))))
  (= (eqv-mut-id a) (eqv-mut-id b)))

(let* ((k1 (make <eqv-mut> #:id 1))
       (k2 (make <eqv-mut> #:id 2))
       (al (list (cons k1 'first) (cons k2 'second))))
  (set! eqv-mut-target al)
  (set! eqv-mut-fired #f)
  (let ((r-assv (cdr (assv k2 al)))
        (r-assv-ref (assv-ref al k2)))
    ;; Also test sloppy-memv & memv on a list whose tail is mutated into a non-pair / new tail
    (let ((ls (list k1 k2)))
      (set! eqv-mut-target #f)
      (let ((r-memv (eqv-mut-id (car (memv k2 ls))))
            (r-smemv (eqv-mut-id (car (sloppy-memv k2 ls)))))
        (write (list 'list-eqv-callback r-assv r-assv-ref r-memv r-smemv))
        (newline)))))

;; environments.cpp: custom eval-environment stack realloc + deep chain stack-overflow
(let ((ev (make-eval-environment (make-leaf-environment) (make-leaf-environment))))
  (environment-define ev 'alpha 123)
  (let ((r-ref (environment-ref ev 'alpha))
        (r-cell (cdr (environment-cell ev 'alpha #f))))
    (let lp ((i 0) (e (make-leaf-environment)))
      (if (< i 2500)
          (lp (+ i 1) (make-eval-environment (make-leaf-environment) e))
          (let ((r-deep (catch-key (lambda () (environment-bound? e 'missing)))))
            (write (list 'env-hardening r-ref r-cell (or (eq? r-deep #f) (eq? r-deep 'stack-overflow))))
            (newline))))))

;; 10. Runtime P0-3: GOOPS slot protection (@slot-ref / @slot-set! / %fast-slot-set! / %prep-layout! / %allocate-instance)
(define-class <slot-guard-cls> ()
  (a #:init-keyword #:a #:init-value 10))
(let* ((g-slot-ref (@@ (oop goops) @slot-ref))
       (g-slot-set! (@@ (oop goops) @slot-set!))
       (g-fast-set! (@@ (oop goops) %fast-slot-set!))
       (g-alloc-inst (@@ (oop goops) %allocate-instance))
       (inst (make <slot-guard-cls> #:a 55))
       (r-ok (g-slot-ref inst 0))
       ;; Slot 6 on a class vtable (<slot-guard-cls>) is unboxed 'u''r' (SI_HASHSETS); must reject!
       (r-unboxed-read (catch-key (lambda () (g-slot-ref <slot-guard-cls> 6))))
       ;; Slot 3 on a class vtable is opaque 'p''o'; must reject read!
       (r-opaque-read (catch-key (lambda () (g-slot-ref <slot-guard-cls> 3))))
       ;; Tail-array struct slot 0 holds unboxed tail_len (1000); must reject instead of forging SCM!
       (tail-s (make-struct (make-vtable "pW") 1000))
       (r-tail-len-read (catch-key (lambda () (g-slot-ref tail-s 0))))
       ;; Slot 0 on a vtable is read-only 'p''r' (SI_LAYOUT); must reject write!
       (r-ro-write (catch-key (lambda () (g-slot-set! <slot-guard-cls> 0 'evil))))
       (r-fast-ro-write (catch-key (lambda () (g-fast-set! <slot-guard-cls> 0 'evil))))
       ;; %allocate-instance rejects non-class
       (r-alloc-bad (catch-key (lambda () (g-alloc-inst 123 '())))))
  (write (list 'goops-slot-safety r-ok r-unboxed-read r-opaque-read r-tail-len-read r-ro-write r-fast-ro-write r-alloc-bad))
  (newline))

;; 11. Runtime P0-4 + P1-2: hashtab.cpp (hashv-remove!/hashv-set! re-entrant GOOPS eqv? + vector bucket cycle)
(define-class <ht-key> ()
  (k #:init-keyword #:k #:getter ht-key-val))
(define ht-reenter-table #f)
(define ht-reenter-done #f)
(define-method (eqv? (a <ht-key>) (b <ht-key>))
  (if (and ht-reenter-table (not ht-reenter-done))
      (begin
        (set! ht-reenter-done #t)
        (grow-stack 60)
        (do ((i 0 (+ i 1))) ((= i 40))
          (hashv-set! ht-reenter-table (+ 1000 i) i))))
  (= (ht-key-val a) (ht-key-val b)))

(let* ((ht (make-hash-table 3))
       (k1 (make <ht-key> #:k 7))
       (k2 (make <ht-key> #:k 7)))
  (hashv-set! ht k1 'orig)
  (set! ht-reenter-table ht)
  (set! ht-reenter-done #f)
  (hashv-set! ht k2 'updated)
  (let ((after-set (hashv-ref ht k2)))
    (set! ht-reenter-done #f)
    (hashv-remove! ht k2)
    (let ((after-rem (hashv-ref ht k2 'gone)))
      ;; Circular bucket in vector-backed hash table must error instead of hanging!
      (let* ((cyc (cons (cons 'a 1) '()))
             (vtab (vector cyc)))
        (set-cdr! cyc cyc)
        (let ((r-cyc-ref (catch-key (lambda () (hashq-ref vtab 'missing))))
              (r-cyc-set (catch-key (lambda () (hashq-set! vtab 'missing 2))))
              (r-cyc-rem (catch-key (lambda () (hashq-remove! vtab 'missing)))))
          (write (list 'hashtab-hardening after-set after-rem r-cyc-ref r-cyc-set r-cyc-rem))
          (newline))))))

;; 12. Runtime P0-5 + P1-1..P1-4: all 6 signed int64/float UB fixes & C-stack / cycle / alloc guards
(let* ((i64-min -9223372036854775808)
       (i64-max 9223372036854775807)
       ;; print.cpp: empty array dim starting at INT64_MIN (0 length: lb=INT64_MIN, ub=INT64_MIN-1? Use shared/0-len or empty)
       (arr-empty (make-array 0 (list i64-min (- i64-min 0))))
       (s-empty (string? (object->string arr-empty write)))
       ;; read.cpp: #1@INT64_MAX:2 overflow
       (r-read-ovf (catch-key (lambda () (call-with-input-string "#1@9223372036854775807:2(1 2)" read))))
       ;; ports.cpp: seek overflow & string-port > 64MB resize cap
       (sp (open-output-string))
       (r-seek-ovf (catch-key (lambda () (seek sp i64-max SEEK_CUR))))
       (r-seek-cap (catch-key (lambda () (seek sp 200000000 SEEK_SET))))
       ;; posix.cpp: select float overflow & circular list
       (r-sel-flt (catch-key (lambda () (select '() '() '() 1e30))))
       (cyc-l (list 0))
       (_ (set-cdr! cyc-l cyc-l))
       (r-sel-cyc (catch-key (lambda () (select cyc-l '() '() 0))))
       ;; vectors.cpp: vector-move-right! s2 = INT64_MAX overflow
       (v1 (vector 1 2 3))
       (v2 (vector 4 5 6))
       (r-vmove-ovf (catch-key (lambda () (vector-move-right! v1 0 2 v2 i64-max))))
       ;; arrays.cpp: rank > 256 rejected cleanly
       (r-rank-cap (catch-key (lambda () (apply make-array 0 (make-list 300 1)))))
       ;; list.cpp: make-list huge cap
       (r-mlist-cap (catch-key (lambda () (make-list 100000000))))
       ;; misc.cpp: run-asyncs circular list rejected cleanly
       (r-async-cyc (catch-key (lambda () (run-asyncs cyc-l))))
       ;; posix.cpp: environ circular list rejected cleanly
       (r-env-cyc (catch-key (lambda () (environ cyc-l))))
       ;; properties.cpp: procedure-properties iterative (no stack overflow on deep chain)
       (p-base (lambda (x) x))
       (_2 (set-procedure-property! p-base 'tag 'root))
       (r-prop (let lp ((i 0) (p p-base))
                 (if (< i 500)
                     (let ((np (lambda (x) (p x))))
                       (set-procedure-property! np 'depth i)
                       (lp (+ i 1) np))
                     (assq-ref (procedure-properties p) 'depth)))))
  (close-port sp)
  (write (list 'ub-and-dos-guards
               s-empty r-read-ovf r-seek-ovf r-seek-cap
               r-sel-flt r-sel-cyc r-vmove-ovf
               r-rank-cap r-mlist-cap r-async-cyc r-env-cyc r-prop))
  (newline))

;; 13. Post-review closure regressions:
;;     (a) Continuation captured inside before-thunk BEFORE takeover throw, resumed from catch handler
;;     (b) Dynamic macro invoked with improper (dotted) argument list
;;     (c) Guardian-resurrected JIT cluster member keeps sibling BytecodeObj alive
(let ((log '())
      (k1 #f)
      (c2 #f)
      (phase 0))
  (define (push! x) (set! log (cons x log)))
  (let ((res (catch 'pre-takeover-boom
               (lambda ()
                 (dynamic-wind
                   (lambda ()
                     (push! (list 'before phase))
                     (if (= phase 1)
                         (let ((v (call/cc (lambda (k) (set! c2 k) 'first))))
                           (push! (list 'before-after-cc v))
                           (if (eq? v 'first)
                               (throw 'pre-takeover-boom 'from-before)))))
                   (lambda ()
                     (let ((x (call/cc (lambda (k) (set! k1 k) 'init))))
                       (push! (list 'body x))
                       x))
                   (lambda () #f)))
               (lambda (k v)
                 (push! (list 'handler v))
                 (if (= phase 1)
                     (begin
                       (set! phase 2)
                       (c2 'resume-before)))
                 'handled))))
    (push! (list 'done res)))
  (if (= phase 0)
      (begin
        (set! phase 1)
        (k1 'resumed-k1)))
  (let ((r-dotted-mac ((lambda (m) (m . 42))
                       (procedure->macro (lambda (e env) (list 'quote (cdr e))))))
        (g (make-guardian)))
    (join-thread
      (call-with-new-thread
        (lambda ()
          (let ((m (make-module 31 (list (resolve-interface '(guile))))))
            (eval '(begin
                     (define (g-sib x) (+ x 10))
                     (define (g-entry x) (if (= x 0) (g-sib 5) (+ 1 (g-entry (- x 1))))))
                  m)
            (let ((entry (module-ref m 'g-entry)))
              (do ((i 0 (+ i 1))) ((= i 30)) (entry 3))
              (g entry)
              #t)))))
    (join-thread (call-with-new-thread (lambda () (apply + (make-list 32 1)))))
    (let scrub ((d 48)) (if (> d 0) (+ 1 (scrub (- d 1))) 0))
    (gc) (gc)
    (let ((resurrected (g)))
      (write (list 'post-review-closure
                   (reverse log)
                   r-dotted-mac
                   (if (procedure? resurrected) (resurrected 3) 'not-collected-ok)))
      (newline))))
