;; Reproduces: Incomplete thread & condition-variable primitives (src/misc.cpp:165-230)
;;
;; `guile_cpp` defines `make-mutex`, `lock-mutex`, `make-condition-variable`,
;; `signal-condition-variable`, and `broadcast-condition-variable`, but leaves
;; `wait-condition-variable`, `call-with-new-thread`, and `join-thread` unbound,
;; breaking `(ice-9 threads)` (`par-map`, `n-par-for-each`, condition variable waits).

(define has-condvar-api
  (list (defined? 'make-condition-variable)
        (defined? 'signal-condition-variable)
        (defined? 'wait-condition-variable)
        (defined? 'call-with-new-thread)
        (defined? 'join-thread)))

(write has-condvar-api)
(newline)
