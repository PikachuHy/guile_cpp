Run from the repository root using GNU Guile 1.8.8 as the runner:
  /path/to/guile-1.8 -q -s tests/run-scheme-regressions.scm /path/to/target-guile
For the C++ interpreter, optionally append --no-jit or --jit.
The runner exits 1 for mismatches and 0 when every case passes.
Each case runs in a fresh process and uses its paired .expected file.
seek-eof uses a temporary directory and removes its files afterward.
When using GNU Guile as the target, the GOOPS cases need its SRFI extension
libraries. If Guile cannot find them, add the directory reported by the
matching `guile-config info libdir` to LTDL_LIBRARY_PATH.

Results for the 16 cases added after f2a3e7c on macOS arm64.
GNU Guile 1.8.8 passes all 16, with a pthread-enabled build for
worker-async-after-parent-unblocks. Each C++ engine passes 0/16 on
f2a3e7c and 7/16 on 8fa60ef. Of the previous 16 cases, all three engines
now pass 15. The remaining case, write-keyword-backslash, also checks
character codes so running the harness with the C++ reader exposes it.

Results for the 16 cases added after 8fa60ef on macOS arm64.
GNU Guile 1.8.8 matches all 16 expected results. The system-async and
thread-handler cases use a pthread-enabled build. On 8fa60ef, each of
CEK, VM and JIT passes 0/16. Six of the cases passed on all three engines
before 8fa60ef. All 19 cases added after 22d6fcb now pass on all three.

Results for the 19 cases added after 22d6fcb on macOS arm64.
GNU Guile 1.8.8 matches all 19 expected results. The two thread cases were
verified with a pthread-enabled build. On 22d6fcb, CEK passes 1/19 and VM
and JIT each pass 0/19. Eleven cases passed on all three engines before
this commit. All 14 cases added after 7cebfc9 now pass on all three engines.
The existing threads-posix-time-and-search-path expectation was updated to
match GNU Guile 1.8.8, which returns absolute names unchanged.

Results for the 14 cases added after 7cebfc9 on macOS arm64.
GNU Guile 1.8.8 matches all 14 expected results when a pthread-enabled
build is used for thread-identity-and-fluid. A build without thread support
reports no-thread-backend for that case. The C++ implementation passes
1/14 with --engine=cek and 0/14 with both --engine=vm and --engine=jit.
All 18 cases added after d291e1c now pass on each of the three engines.

Results for the 18 cases added after d291e1c on macOS arm64.
GNU Guile 1.8.8 passes all 18. With --engine=cek, --engine=vm and
--engine=jit the C++ implementation passes 7, 1 and 0 respectively.
3 cases passed with both --jit and --no-jit on the parent eb25018.

Results for the 13 cases added after a1d407d on macOS arm64.
  Case                          GNU 1.8.8   C++ --jit   C++ --no-jit
  callcc-reenter-sort           PASS        FAIL        FAIL
  callcc-reenter-hash-for-each  PASS        FAIL        FAIL
  callcc-reenter-output-string  PASS        FAIL        FAIL
  gc-pacing-external-bytes      PASS        FAIL        FAIL
  jit-global-set-heap-scan      PASS        FAIL        PASS
  primitive-rebind-restore      PASS        FAIL        FAIL
  bignum-ntt-cliff              PASS        FAIL        FAIL
  alloc-huge-catchable          abort       abort       abort
  read-deep-nesting             SIGSEGV     SIGSEGV     SIGSEGV
  gc-root-reader-vector         PASS        PASS        PASS
  gc-root-variable-set          PASS        PASS        PASS
  gc-root-bind                  PASS        PASS        PASS
  bignum-fft-max-digits         FAIL        PASS        PASS
The three callcc-reenter cases re-enter a continuation captured inside a
C++ callback; the interpreter silently skips the rest of the top-level form
and still exits 0. jit-global-set-heap-scan, primitive-rebind-restore and
bignum-ntt-cliff are timing ratios with wide margins (observed 4x, 17x and
60x against limits of 1x, 2x and 4x). alloc-huge-catchable and
read-deep-nesting also crash GNU 1.8.8, so their expected files state the
target behaviour. bignum-fft-max-digits checks products modulo independent
primes; its expected file was verified with Python because GNU 1.8.8 itself
reports false mismatches. The gc-root-* cases are latent guards: they pass
today only because conservative stack scanning or nursery tenuring hides
the missing roots, and are meant to fail under a future GC stress mode.

Results for the 20 cases added after 0bc68df on macOS arm64.
GNU Guile 1.8.8 passes 20/20. On 0bc68df, --jit passes 0/20 and
--no-jit passes 0/20. Both modes pass all 94 previously registered cases.
On 0d04553, --jit passes 8/20 and --no-jit passes 8/20 of the new cases.

Results for the 19 cases added after 0d04553 on macOS arm64.
GNU Guile 1.8.8 passes all 19. Both C++ execution modes fail each new
case and pass all 61 earlier cases. Four of the new cases also pass on
1050fb4 with either JIT setting: primitive-eval-reused-source,
procedure-source-atomic-macro, system-async-fifo and select-split-timeout.

Results for the 18 cases added after 1050fb4 on macOS arm64.
GNU Guile 1.8.8 passes all 18. The ARM64 JIT fails all 18. The C++ interpreter
with --no-jit passes jit-rebound-branch and fails the other 17. All 43 earlier
cases pass on 1050fb4 with either JIT setting.

collected-file-output uses two ports on a private regular file and removes
its directory entry immediately. A weak reference confirms that the writer
was collected before the reader checks the file contents. blocked-signal-coalesce
sends SIGUSR1 only to the test process. The fractional select timeout is
tested with a ready descriptor, so the assertion needs no timing tolerance.

Results for the seventeen cases added after b5ee112, verified on macOS arm64
against GNU Guile 1.8.8. Each paired .expected file contains the GNU result.

  Case                            GNU 1.8.8  C++ --no-jit  C++ --jit
  jit-call-operator-snapshot      PASS       PASS          FAIL
  jit-tail-callback-replay        PASS       PASS          FAIL
  jit-rebound-primitive           PASS       PASS          FAIL
  jit-abs-signed-zero             PASS       FAIL          FAIL
  macro-internal-binding-shadow   PASS       FAIL          FAIL
  internal-define-macro-once      PASS       FAIL          FAIL
  procedure-source-internal-letrec PASS      FAIL          FAIL
  start-stack-id                  PASS       FAIL          FAIL
  pending-signal-handler          PASS       FAIL          FAIL
  continuation-blocked-asyncs     PASS       FAIL          FAIL
  system-async-procedure          PASS       FAIL          FAIL
  sigaction-current-thread        PASS       FAIL          FAIL
  close-port-error-state          PASS       FAIL          FAIL
  soft-port-close-result          PASS       FAIL          FAIL
  socketpair-buffered-reply       PASS       FAIL          FAIL
  pipe-failed-seek-buffer         PASS       FAIL          FAIL
  unbuffered-write-close          PASS       FAIL          FAIL

The operator-snapshot case gives the same expected result for either operand
evaluation order. The signed-zero case uses GNU 1.8.8's observable result
for abs. The buffered socket case uses a local socketpair and shuts down
each write direction so that a lost byte is reported as EOF.
The unbuffered-write-close case isolates the double EPIPE observed in
test-suite/tests/popen.test ("open-output-pipe" / "no duplicate").

Results for the nine cases added after b3c9158, verified on macOS arm64.
Each column shows the values printed by the case. The GNU column gives the
expected values.

  Case                          GNU 1.8.8              C++ --no-jit        C++ --jit
  jit-indirect-callback-once    80 1/3 81              80 1/3 81           80 1/3 82
  jit-goops-rebind              12 12                  12 12               3 12
  procedure-source-roundtrip    #t                     read-error          read-error
  named-let-parameter-shadow    5                      88                  88
  named-let-letrec-shadow       2                      unbound-variable    unbound-variable
  make-stack-missing-procedure  (#t #t #t)             (#t #f #f)          (#t #f #f)
  blocked-asyncs-signal         0 1                    1 1                 1 1
  read-char-signal              inside-read            after-read          after-read
  close-port-flush-error        buffered system-error  buffered #t         buffered #t

The stack case checks for an initial stack, then for #f after each of two
cuts by an absent procedure. The read-char case asks a private child process
to close a pipe after two seconds so the read completes even on failure.

Two upstream Scheme files already cover the intermittent failures seen in
the same review: test-suite/tests/gc.test ("Unused modules are removed") and
test-suite/tests/weaks.test (weak-vector and weak-hash cases). The signal
ownership case requires a C++ host with two simultaneously live VMs.

Results for the six cases added after 32d2f48, verified on macOS arm64:

  Case                           GNU 1.8.8    C++ --no-jit   C++ --jit
  jit-callee-bailout-side-effect  PASS         PASS           FAIL
  sigaction-compute-delivery      PASS         FAIL           FAIL
  internal-define-quote-capture   PASS         FAIL           FAIL
  jit-goops-unary-plus            PASS         PASS           FAIL
  make-stack-cut                  PASS         FAIL           FAIL
  select-vector-result            PASS         FAIL           FAIL

The cross-function JIT case warms the callee before defining the caller.
The signal case sends SIGUSR1 to its own process and checks the count after
at most half a second of computation, then again after a zero-timeout select.
The stack case measures the captured continuation before cutting its frames.

On 32d2f48 the original eleven cases pass in both C++ modes. With the six
additional cases, the full runner passes 11/17 with --jit and 13/17 with
--no-jit. Homebrew GNU Guile 1.8.8 passes 16/17. The older exact-expt
case prints (1 -1 1) with an expected (1 -1 0).

Two other findings require native checks. Destroying an uninitialized VM
while another VM owns a signal handler requires a C++ host. Checking the
lifetime of remembered objects during a major GC requires native diagnostics.

Historical results for the five cases added after 0f69b4d, on macOS arm64:
Each .expected file contains the GNU Guile 1.8.8 result.

  Case                     GNU 1.8.8    C++ --no-jit       C++ --jit
  jit-bailout-side-effect  40 1/3 41    40 1/3 41          40 1/3 42
  jit-mixed-sum            1.5          1.5                0.5
  quote-shadow-capture     1 1 1        1 0 0              1 0 0
  select-buffered-pipe     #\a #t 1 #\b  #\a #t 0 #\b        #\a #t 0 #\b
  sigaction-handler        #t           #f                 #f

The first two cases warm up with integers before changing the argument type.
The pipe case uses a zero timeout. The signal case only installs and queries
the handler in its own process. To run one case from the repository root:
  ./build/guile --jit -q -s tests/scheme-regressions/jit-bailout-side-effect.scm

At 0f69b4d the eleven-case runner passed 6/11 with --jit and 8/11 with
--no-jit. Homebrew GNU Guile 1.8.8 passed 10/11.

The three stack-frame checks already live in test-suite/tests/continuations.test
and eval.test. The map/call/cc case is r5rs_pitfall.test 8.3, whose comment
accepts both outcomes. Run the original checks from the repository root:
  ./build/guile -q -L . -e main -s test-suite/guile-test \
    --test-suite test-suite/tests --log-file /tmp/guile-frame-map-review.log \
    continuations.test eval.test r5rs_pitfall.test

The host-side rebinding issue requires calling the C++ VM::define API on a
hot callee. Scheme define follows a different invalidation path. VM teardown
and recreation also require a host. Relocation of an installation requires
a separate launch environment.

Historical results for the original six cases on Ubuntu x86-64 at cd6c4b5:
GNU Guile 1.8.8: 6 PASS.
C++ interpreter with --no-jit: 6 FAIL.
The Linux scratch build used -DREG_BASIC=0 to permit compilation.
