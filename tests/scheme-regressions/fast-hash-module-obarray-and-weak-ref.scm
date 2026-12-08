;; R84: Compiled hash-set! / hashv-set! on module obarrays must notify
;; VM::notify_module_sym_change (invalidating mod_var_cache and global caches),
;; and L_HASHQ_REF on weak hash tables must sync_gc() / RELOAD_STK().

(define-module (r84-m1))
(define-module (r84-m2) #:use-module (r84-m1))

(define m1-iface (resolve-interface '(r84-m1)))
(define m1-ob (module-obarray m1-iface))

(define (pub-equal! ob sym val)
  (hash-set! ob sym (make-variable val)))

(define (pub-eqv! ob sym val)
  (hashv-set! ob sym (make-variable val)))

;; Warm up so pub-equal! / pub-eqv! run through compiled bytecode & JIT.
(do ((i 0 (+ i 1))) ((= i 32))
  (pub-equal! m1-ob 'r84-warm-eq i)
  (pub-eqv! m1-ob 'r84-warm-eqv i))

;; 1. Insert new binding via compiled hash-set! after negative lookup caches miss.
(define before-ins-eq (defined? 'r84-fresh-eq))
(pub-equal! m1-ob 'r84-fresh-eq 111)
(define after-ins-eq (defined? 'r84-fresh-eq))
(define val-ins-eq (eval 'r84-fresh-eq (current-module)))

;; 2. Update existing binding via compiled hash-set! after compiled getter cached old variable.
(define (read-fresh-eq) r84-fresh-eq)
(define before-upd-eq (read-fresh-eq))
(pub-equal! m1-ob 'r84-fresh-eq 222)
(define after-upd-eq (read-fresh-eq))

;; 3. Insert & update via compiled hashv-set! on module obarray.
(define before-ins-eqv (defined? 'r84-fresh-eqv))
(pub-eqv! m1-ob 'r84-fresh-eqv 333)
(define after-ins-eqv (defined? 'r84-fresh-eqv))
(define (read-fresh-eqv) r84-fresh-eqv)
(define before-upd-eqv (read-fresh-eqv))
(pub-eqv! m1-ob 'r84-fresh-eqv 444)
(define after-upd-eqv (read-fresh-eqv))

;; 4. Compiled hashq-ref on weak hash table (exercises weak path in L_HASHQ_REF).
(define wt (make-weak-key-hash-table 17))
(define wk (list 'live-key))
(hashq-set! wt wk 'found)
(define (weak-lookup t k) (hashq-ref t k 'miss))
(define weak-res (list (weak-lookup wt wk) (weak-lookup wt (list 'other))))

(write (list before-ins-eq after-ins-eq val-ins-eq
             before-upd-eq after-upd-eq
             before-ins-eqv after-ins-eqv before-upd-eqv after-upd-eqv
             weak-res))
(newline)
