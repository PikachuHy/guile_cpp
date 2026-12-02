;; Run from the repository root:
;; guile -q -s tests/run-scheme-regressions.scm /absolute/path/to/guile [--no-jit]
;; Each case runs in a fresh process so global definitions and continuations
;; cannot alter the runner. Temporary files are removed after each case.
(use-modules (ice-9 popen))
(define interpreter (cadr (command-line)))
(define options (cddr (command-line)))
(define root (getcwd))
(define failures 0)
(define (read-all port)
  (let loop ((items '()))
    (let ((item (read port)))
      (if (eof-object? item) (reverse items)
          (loop (cons item items))))))
(for-each
 (lambda (name)
   (let* ((base (string-append root "/tests/scheme-regressions/" name))
          (expected (call-with-input-file (string-append base ".expected") read))
          (template (string-copy "/tmp/guile-regression-XXXXXX"))
          (reservation (mkstemp! template)))
     (close-port reservation)
     (delete-file template)
     (mkdir template)
     (dynamic-wind
       (lambda () (chdir template))
       (lambda ()
         (let* ((port (apply open-pipe* OPEN_READ interpreter
                             (append options (list "-q" "-s" (string-append base ".scm")))))
                (actual (read-all port))
                (status (close-pipe port))
                (ok (and (= status 0) (equal? expected actual))))
           (display (if ok "PASS " "FAIL ")) (display name) (newline)
           (if (not ok)
               (begin
                 (set! failures (+ failures 1))
                 (display "  expected ") (write expected) (newline)
                 (display "  actual   ") (write actual) (newline)))))
       (lambda ()
         (chdir root)
         (for-each (lambda (file)
                     (let ((path (string-append template "/" file)))
                       (if (file-exists? path) (delete-file path))))
                   '("seek-buffered.data" "seek-unbuffered.data"))
         (rmdir template)))))
 '("case-shadow" "splice-shadow" "continuation" "string-roundtrip" "exact-expt" "seek-eof"
   "jit-bailout-side-effect" "jit-mixed-sum" "quote-shadow-capture"
   "select-buffered-pipe" "sigaction-handler"
   "jit-callee-bailout-side-effect" "sigaction-compute-delivery"
   "internal-define-quote-capture" "jit-goops-unary-plus"
   "make-stack-cut" "select-vector-result"
   "jit-indirect-callback-once" "jit-goops-rebind" "procedure-source-roundtrip"
   "named-let-parameter-shadow" "named-let-letrec-shadow" "make-stack-missing-procedure"
   "blocked-asyncs-signal" "read-char-signal" "close-port-flush-error"
   "jit-call-operator-snapshot" "jit-tail-callback-replay" "jit-rebound-primitive"
   "jit-abs-signed-zero" "macro-internal-binding-shadow" "internal-define-macro-once"
   "procedure-source-internal-letrec" "start-stack-id" "pending-signal-handler"
   "continuation-blocked-asyncs" "system-async-procedure" "sigaction-current-thread"
   "close-port-error-state" "soft-port-close-result" "socketpair-buffered-reply"
   "pipe-failed-seek-buffer" "unbuffered-write-close"
   "internal-begin-binding" "leading-macro-memoization" "nested-begin-effects"
   "nested-macro-binding-shadow" "stack-id-dynamic-state"
   "expt-negative-zero" "goops-variadic-arithmetic" "imag-part-exactness"
   "jit-rebound-branch" "async-nested-catch"
   "blocked-signal-coalesce" "restore-signals-pending-thunk"
   "collected-file-output" "select-fractional-timeout"
   "setvbuf-invalid-preserves-output" "setvbuf-read-size"
   "socket-address-in-use-errno" "string-port-failed-seek"
   "chained-macro-memoization" "macro-transformer-lexical-env"
   "primitive-eval-reused-source" "procedure-source-atomic-macro"
   "expt-exact-zero-exponent" "expt-inexact-base-bignum-parity"
   "goops-binary-comparison-result" "goops-increment-decrement"
   "async-unwind-fluid-scope" "restore-signals-pending-handler" "system-async-fifo"
   "close-port-direction" "partial-read-nonblocking" "select-split-timeout"
   "setvbuf-replace-input" "setvbuf-zero-size" "soft-port-read-callbacks"
   "string-output-seek-end" "string-port-buffer-operations"
   "jit-spilled-ops" "jit-closure-identity" "jit-slow-abs-error"
   "bytecode-addn-negative-zero" "bytecode-named-let-and-letrec-shadow"
   "bytecode-body-define-shadow" "bytecode-map-rebind-and-check"
   "gc-guardian-weak-and-hooks" "eval-syntax-and-interface-define"
   "eval-nonmemo-macro-and-set" "eval-dynamic-state-and-control"
   "jit-loop-signal-rebind" "eq-list-hash-array-safety"
   "ports-posix-socket-read-print"
   "atomic-macro-captures-begin" "docstring-internal-definition"
   "set-macro-variable-twice" "untaken-macro-branch" "expt-complex-bignum-quadrant"
   "goops-unary-numeric-methods" "minmax-signed-zero-tie"
   "numeric-comparison-singleton" "after-gc-hook-blocked-count" "async-batch-throw"
   "run-asyncs-live-list" "system-async-procedure-identity"
   "array-operation-subrange" "array-printer-empty-dimensions"
   "array-reader-explicit-lengths" "move-fdes-existing-port"
   "partial-io-port-types" "partial-read-position" "partial-read-would-block"
   "shared-array-origin-error"
   "callcc-reenter-sort" "callcc-reenter-hash-for-each"
   "callcc-reenter-output-string" "gc-pacing-external-bytes"
   "jit-global-set-heap-scan" "primitive-rebind-restore" "bignum-ntt-cliff"
   "alloc-huge-catchable" "read-deep-nesting"
   "gc-root-reader-vector" "gc-root-variable-set" "gc-root-bind"
   "bignum-fft-max-digits"
   "random-and-sort-safety" "bigint-fft-tostring-overflow"
   "jit-div-alias-merge-rebind" "bytecode-stack-uaf-and-callcc"
   "gc-weak-alist-and-props" "srfi1-and-srfi60-safety"
   "srfi13-and-srfi14-safety" "regex-time-socket-posix"
   "eval-goops-docstring-and-cc" "ports-arrays-load-read-print"))
(exit (if (= failures 0) 0 1))
