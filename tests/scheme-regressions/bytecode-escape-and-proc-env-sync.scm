;; Reproduces: Quasiquote escape bug in `is_param_call_only`, broken sibling/compiled
;;             `procedure-environment` sync, and stale `mod_var_cache` on `hashq-set!`
;;             (src/bytecode.cpp:386, 2242, 2724; src/eval.cpp:2709, 4325-4345)

;; 1. `is_param_call_only` treats `quasiquote` identically to `quote`, falsely setting
;;    `call_only_arg_mask` on `extract` even though `` `(,k) `` escapes `k`!
(define (make-qq-escaped outer-val)
  (letrec ((extract (lambda (k) `(,k))))
    (car (extract (lambda () 42)))))

(make-qq-escaped 777) ;; call 1 (CEK)
(define escaped-fn (make-qq-escaped 777)) ;; call 2 (compiled bytecode)
(define qq-env-val
  (catch #t
    (lambda () (local-eval 'outer-val (procedure-environment escaped-fn)))
    (lambda (k . a) k)))

;; 2. `procedure-environment` + `local-eval` `set!` must share lexical binding across
;;    sibling closures created in the same lexical frame AND across compiled mutators!
(define (make-siblings v)
  (cons (lambda () v) (lambda () v)))

(make-siblings 10)
(define sibs (make-siblings 10))
(local-eval '(set! v 99) (procedure-environment (car sibs)))
(define sib-after-cek (list ((car sibs)) ((cdr sibs))))

;; Compiled closure inside `local-eval` mutating `v` via `OP_CELL_CAR_SET`:
(define env-mut (local-eval '(lambda (nv) (set! v nv)) (procedure-environment (car sibs))))
(env-mut 55) ;; call 1 (CEK)
(env-mut 88) ;; call 2 (bytecode OP_CELL_CAR_SET!)
(define sib-after-bc (list ((car sibs)) ((cdr sibs))))

;; 3. Compiled `hashq-set!` (`fast_hash_store`) mutating a module obarray must invalidate `mod_var_cache`
(define-module (repro-m1))
(define-module (repro-m2) #:use-module (repro-m1))
(define m1-iface (resolve-interface '(repro-m1)))
(define (pub-var! ob sym val)
  (hashq-set! ob sym (make-variable val)))
(do ((i 0 (+ i 1))) ((= i 20)) (pub-var! (module-obarray m1-iface) 'warmup i))
(define before-pub (defined? 'fresh-sym)) ;; populates negative mod_var_cache
(pub-var! (module-obarray m1-iface) 'fresh-sym 123)
(define after-pub (defined? 'fresh-sym))

(write (list (@@ (guile-user) qq-env-val)
             (@@ (guile-user) sib-after-cek)
             (@@ (guile-user) sib-after-bc)
             (list before-pub after-pub)))
(newline)
