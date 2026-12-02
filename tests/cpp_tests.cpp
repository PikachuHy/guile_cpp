#include "guile_cpp/vm.hpp"
#include <iostream>
#include <cassert>
#include <cmath>
#include <string>
#include <sys/socket.h>

using namespace guile;

static int g_pass = 0;
static int g_fail = 0;

static void check_eval(const std::string& name, const std::string& expr, const std::string& expected) {
    try {
        SCM r = vm().eval_string(expr);
        std::string got = vm().write_to_string(r, false);
        if (got == expected) {
            ++g_pass;
        } else {
            ++g_fail;
            std::cerr << "FAIL [" << name << "]: expr=" << expr
                      << " expected=" << expected << " got=" << got << "\n";
        }
    } catch (const SchemeThrow& ex) {
        ++g_fail;
        std::cerr << "THROW [" << name << "]: expr=" << expr
                  << " key=" << vm().write_to_string(ex.key, false)
                  << " args=" << vm().write_to_string(ex.args, false) << "\n";
    }
}

int main() {
    volatile int stack_anchor = 0;
    auto& v = vm();

    // First test core VM without boot-9
    v.init(const_cast<int*>(&stack_anchor), false);

    // 1. Arithmetic & Numeric Tower
    check_eval("fixnum add", "(+ 1 2 3 4)", "10");
    check_eval("bignum fact", "(let loop ((n 30) (acc 1)) (if (= n 0) acc (loop (- n 1) (* acc n))))",
               "265252859812191058636308480000000");
    check_eval("fraction add", "(+ 1/3 1/6)", "1/2");
    check_eval("fraction exact", "(exact? (+ 1/3 2/3))", "#t");
    check_eval("fraction reduce", "(+ 1/3 2/3)", "1");
    check_eval("complex mul", "(* 0+1i 0+1i)", "-1.0");
    check_eval("bitwise", "(list (logand 12 10) (logior 12 10) (logxor 12 10) (ash 1 10) (logcount 7))",
               "(8 14 6 1024 3)");

    // 2. Proper Tail Recursion (100,000 iterations)
    check_eval("tco 100k", "(let loop ((n 100000) (acc 0)) (if (= n 0) acc (loop (- n 1) (+ acc 1))))", "100000");

    // 3. Closures & Lexical Scope & Shadowing
    check_eval("closure", "(((lambda (x) (lambda (y) (+ x y))) 10) 32)", "42");
    check_eval("syntax shadow", "(let ((if 10) (lambda 32)) (+ if lambda))", "42");
    check_eval("internal define", "(let ((x 1)) (define (a n) (if (= n 0) #t (b (- n 1)))) (define (b n) (if (= n 0) #f (a (- n 1)))) (list (a 10) (a 11)))", "(#t #f)");

    // 4. Multi-shot call/cc + dynamic-wind
    check_eval("call/cc escape", "(+ 1 (call-with-current-continuation (lambda (k) (+ 2 (k 41)))))", "42");
    check_eval("call/cc multishot", R"(
        (let ((k #f) (n 0))
          (let ((v (call-with-current-continuation (lambda (c) (set! k c) 1))))
            (set! n (+ n v))
            (if (< n 10) (k (+ v 1)) n)))
    )", "10");
    check_eval("dynamic-wind + call/cc", R"(
        (let ((log '()) (k #f))
          (let ((r (dynamic-wind
                     (lambda () (set! log (cons 'in log)))
                     (lambda ()
                       (call-with-current-continuation (lambda (c) (set! k c) 'first)))
                     (lambda () (set! log (cons 'out log))))))
            (if (eq? r 'first) (k 'second) (reverse log))))
    )", "(in out in out)");

    // 5. Catch / Throw / Values / Fluids
    check_eval("catch/throw", "(catch 'my-err (lambda () (+ 1 (throw 'my-err 42))) (lambda (k v) (list k v)))",
               "(my-err 42)");
    check_eval("values", "(call-with-values (lambda () (values 1 2 3)) (lambda (a b c) (+ a b c)))", "6");
    check_eval("fluids", "(let ((f (make-fluid 1))) (let ((a (with-fluid* f 99 (lambda () (fluid-ref f))))) (list a (fluid-ref f))))",
               "(99 1)");

    // 6. Quasiquote
    check_eval("quasiquote", "(let ((x 2) (y '(3 4))) `(1 ,x ,@y 5))", "(1 2 3 4 5)");

    // 7. Structs & Vtables
    check_eval("structs", R"(
        (let* ((vt (make-vtable "pwpw"))
               (s (make-struct vt 0 'hello 42)))
          (struct-set! s 1 99)
          (list (struct? s) (struct-vtable? vt) (struct-ref s 0) (struct-ref s 1)))
    )", "(#t #t hello 99)");

    // 8. Hash tables & GC & Guardians
    check_eval("hashtab", R"(
        (let ((h (make-hash-table 11)))
          (hash-set! h "abc" 123)
          (hash-ref h "abc"))
    )", "123");
    check_eval("gc run", "(begin (gc) #t)", "#t");

    // 9. Strings, Regex, Ports
    check_eval("string port", R"(
        (let ((p (open-output-string)))
          (display "hi " p)
          (write '(1 2) p)
          (get-output-string p))
    )", "\"hi (1 2)\"");
    check_eval("regex", "(vector? (regexp-exec (make-regexp \"[0-9]+\") \"abc123def\"))", "#t");

    // 10. Now boot real Guile 1.8.8 ice-9/boot-9.scm!!
    try {
        v.load_startup_files();
        ++g_pass;
        std::cout << "BOOTED ice-9/boot-9.scm SUCCESSFULLY!\n";
    } catch (const SchemeThrow& ex) {
        ++g_fail;
        std::cerr << "FAIL [boot-9.scm]: key=" << v.write_to_string(ex.key, false)
                  << " args=" << v.write_to_string(ex.args, false) << "\n";
    }

    if (g_fail == 0) {
        check_eval("booted defmacro", "(begin (define-macro (my-when c . b) `(if ,c (begin ,@b))) (my-when #t 1 2 42))", "42");
        check_eval("booted modules", "(begin (use-modules (srfi srfi-1)) (fold + 0 '(1 2 3 4 5)))", "15");
        check_eval("booted format", "(begin (use-modules (ice-9 format)) (format #f \"~D-~A\" 42 'ok))", "\"42-ok\"");

        // 11. Exact IEEE 754 bignum/fraction rounding & numeric tower
        check_eval("bignum ieee rounding",
                   "(= (exact->inexact (+ (ash 1 53) 1)) (exact->inexact (ash 1 53)))", "#t");
        check_eval("bignum ieee round-to-even up",
                   "(= (exact->inexact (+ (ash 1 53) 3)) (exact->inexact (+ (ash 1 53) 4)))", "#t");
        check_eval("rationalize exact",
                   "(rationalize 3/10 1/10)", "1/3");
        check_eval("number->string base 36",
                   "(number->string 1295 36)", "\"zz\"");

        // 12. SRFI-61 generalized cond & hygienic else/=>
        check_eval("srfi-61 multival",
                   "(cond ((values 1 2) (lambda (a b) (= (+ a b) 3)) => (lambda (a b) (list b a))) (else #f))",
                   "(2 1)");
        check_eval("cond hygienic else",
                   "(let ((else 'ok)) (cond (else)))", "ok");

        // 13. First-class environments & weak observer GC
        check_eval("first-class environments", R"(
            (let* ((local (make-leaf-environment))
                   (imp (make-leaf-environment))
                   (env (make-eval-environment local imp))
                   (count 0)
                   (obs (lambda (e) (set! count (+ count 1)))))
              (environment-define imp 'x 10)
              (environment-observe env obs)
              (environment-define env 'y 20)
              (list (environment-ref env 'x) (environment-ref env 'y) count))
        )", "(10 20 1)");

        // 14. GOOPS OOP (classes, inheritance, generics, class redefinition)
        check_eval("goops class & generic", R"(
            (begin
              (use-modules (oop goops))
              (define-class <point> ()
                (x #:init-value 0 #:init-keyword #:x #:accessor point-x)
                (y #:init-value 0 #:init-keyword #:y #:accessor point-y))
              (define-method (norm2 (p <point>))
                (+ (* (point-x p) (point-x p)) (* (point-y p) (point-y p))))
              (let ((p (make <point> #:x 3 #:y 4)))
                (list (is-a? p <point>) (norm2 p))))
        )", "(#t 25)");
        check_eval("goops class redefinition", R"(
            (begin
              (use-modules (oop goops))
              (define-class <box> ()
                (val #:init-value 1 #:init-keyword #:val #:accessor box-val))
              (define b (make <box> #:val 42))
              (define-class <box> ()
                (val #:init-value 0 #:accessor box-val)
                (tag #:init-value 'v2 #:accessor box-tag))
              (list (box-val b) (box-tag b)))
        )", "(42 v2)");

        // 15. Socket address & byte-order helpers
        check_eval("socket ipv6 roundtrip",
                   "(inet-ntop AF_INET6 (inet-pton AF_INET6 \"2001:db8::1\"))",
                   "\"2001:db8::1\"");
        check_eval("socket address vector",
                   "(let ((sa (make-socket-address AF_INET INADDR_LOOPBACK 8080))) (list (sockaddr:fam sa) (sockaddr:port sa)))",
                   "(" + std::to_string(AF_INET) + " 8080)");

        // 16. GC stress test (200k allocations + forced collections + weak hash table)
        check_eval("gc stress 200k", R"(
            (let ((wh (make-weak-key-hash-table 61)))
              (let loop ((i 0) (acc 0))
                (if (= i 200000)
                    (begin (gc) acc)
                    (let ((p (cons i (+ i 1))))
                      (if (= (modulo i 50000) 0) (gc))
                      (loop (+ i 1) (+ acc (- (cdr p) (car p))))))))
        )", "200000");

        // 17. ARM64 Native JIT correctness, overflow/flonum bailout, keyword eq?, epoch invalidation
        check_eval("jit tak & fib & ack", R"(
            (begin
              (define (jit-tak x y z)
                (if (not (< y x)) z
                    (jit-tak (jit-tak (- x 1) y z)
                             (jit-tak (- y 1) z x)
                             (jit-tak (- z 1) x y))))
              (define (jit-fib n)
                (if (< n 2) n (+ (jit-fib (- n 1)) (jit-fib (- n 2)))))
              (define (jit-ack m n)
                (cond ((= m 0) (+ n 1))
                      ((= n 0) (jit-ack (- m 1) 1))
                      (else (jit-ack (- m 1) (jit-ack m (- n 1))))))
              (list (jit-tak 18 12 6) (jit-fib 28) (jit-ack 3 7)))
        )", "(7 317811 1021)");

        check_eval("jit fixnum overflow & flonum bailout", R"(
            (begin
              (define (jit-fact n acc)
                (if (= n 0) acc (jit-fact (- n 1) (* n acc))))
              (define (jit-add a b) (+ a b))
              (define big (expt 2 60))
              ;; Warm up JIT with fixnums, then trigger overflow & flonum bailouts
              (jit-add 1 2) (jit-add 3 4) (jit-add 5 6)
              (jit-fact 5 1) (jit-fact 6 1) (jit-fact 7 1)
              (list (jit-fact 30 1)
                    (jit-add big big)
                    (jit-tak 6.0 4.0 2.0)))
        )", "(265252859812191058636308480000000 2305843009213693952 3.0)");

        check_eval("jit epoch & sibling invalidation", R"(
            (begin
              (define (jit-leaf x) (+ x 1))
              (define (jit-caller n acc)
                (if (= n 0) acc (jit-caller (- n 1) (jit-leaf acc))))
              ;; Warm up both functions so jit-caller directly calls jit-leaf
              (jit-leaf 1) (jit-leaf 2) (jit-leaf 3)
              (define r1 (jit-caller 10 0))
              (define r2 (jit-caller 10 0))
              ;; Rebind jit-leaf -> must invalidate jit-caller's JIT code via jit_epoch!
              (set! jit-leaf (lambda (x) (+ x 10)))
              (define r3 (jit-caller 10 0))
              (list r1 r2 r3))
        )", "(10 10 100)");

        check_eval("jit keyword eq? safety", R"(
            (begin
              (define (jit-eq-loop n a b)
                (if (= n 0) (eq? a b) (jit-eq-loop (- n 1) a b)))
              (list (jit-eq-loop 5 #:alpha #:alpha)
                    (jit-eq-loop 5 #:alpha #:beta)))
        )", "(#t #f)");

        check_eval("jit primitive rebind invalidation", R"(
            (begin
              (define (jit-lt a b) (< a b))
              (jit-lt 1 2) (jit-lt 2 1) (jit-lt 3 4)
              (define orig-< <)
              (define r-before (jit-lt 1 2))
              (set! < (lambda (a b) (orig-< b a)))
              (define r-after (jit-lt 1 2))
              (set! < orig-<)
              (list r-before r-after))
        )", "(#t #f)");
        // Restore fast_arith_ok since `<` was restored to `orig-<` above, so subsequent JIT tests actually execute on ARM64 JIT!
        vm().fast_arith_ok = true;

        // 18. ARM64 CPS / Closure / Cheney Nursery / Escaping Closure Promotion JIT tests
        check_eval("jit cpstak & nursery scavenge stress", R"(
            (begin
              (define (jit-cpstak x y z)
                (letrec ((takl (lambda (x y z k)
                                 (if (not (< y x))
                                     (k z)
                                     (takl (- x 1) y z
                                           (lambda (v1)
                                             (takl (- y 1) z x
                                                   (lambda (v2)
                                                     (takl (- z 1) x y
                                                           (lambda (v3)
                                                             (takl v1 v2 v3 k)))))))))))
                  (takl x y z (lambda (v) v))))
              ;; First call runs cpstak in CEK, second call compiles cpstak to bytecode; both exercise nursery scavenges!
              (list (jit-cpstak 18 12 6)
                    (jit-cpstak 24 16 8)
                    (jit-cpstak 6.0 4.0 2.0)))
        )", "(7 9 3.0)");

        check_eval("jit escaping nursery closure promotion", R"(
            (begin
              (define (make-chain n acc)
                (if (= n 0)
                    acc
                    (make-chain (- n 1) (lambda (x) (acc (+ x n))))))
              (define id (lambda (v) v))
              ;; Warm up JIT and return a deep chain of promoted nursery closures!
              (define f1 (make-chain 10 id))
              (define f2 (make-chain 50 id))
              (define f3 (make-chain 100 id))
              (gc)
              (list (f1 0) (f2 0) (f3 0)))
        )", "(55 1275 5050)");

        check_eval("jit mutual letrec & dynamic set! safety", R"(
            (begin
              (define (run-even-odd n)
                (letrec ((ev? (lambda (k) (if (= k 0) #t (od? (- k 1)))))
                         (od? (lambda (k) (if (= k 0) #f (ev? (- k 1))))))
                  (list (ev? n) (od? n))))
              ;; Also test mutating a letrec cell after JIT warmup!
              (define (test-mut-letrec)
                (letrec ((f (lambda (n) (if (= n 0) 0 (+ 1 (f (- n 1)))))))
                  (let* ((a (f 10))
                         (b (f 10))
                         (old-f f))
                    (set! f (lambda (n) (* n 100)))
                    (let ((c (old-f 5)))
                      (list a b c)))))
              (list (run-even-odd 1000) (run-even-odd 1001) (test-mut-letrec)))
        )", "((#t #f) (#f #t) (10 10 401))");

        check_eval("jit nqueens & nursery cons list promotion across GC", R"(
            (begin
              (define (safe? row dist placed)
                (if (null? placed)
                    #t
                    (and (not (= (car placed) row))
                         (not (= (abs (- (car placed) row)) dist))
                         (safe? row (+ dist 1) (cdr placed)))))
              (define (queens n)
                (define (solve k placed)
                  (if (= k n)
                      1
                      (let loop ((i 0) (total 0))
                        (if (= i n)
                            total
                            (loop (+ i 1)
                                  (+ total (if (safe? i 1 placed)
                                               (solve (+ k 1) (cons i placed))
                                               0)))))))
                (solve 0 '()))
              (define (build-list n acc)
                (if (= n 0) acc (build-list (- n 1) (cons n acc))))
              (define big (build-list 5000 '()))
              (gc)
              (list (queens 8) (queens 10) (length big) (car big) (car (reverse big))))
        )", "(92 724 5000 1 5000)");

        check_eval("jit sieve, vector-set! write barrier & non-restarting exceptions", R"(
            (begin
              (define (sieve n)
                (let ((v (make-vector (+ n 1) #t)))
                  (let loop ((i 2) (count 0))
                    (if (> i n)
                        count
                        (if (vector-ref v i)
                            (begin
                              (let clear ((j (* i i)))
                                (if (<= j n)
                                    (begin (vector-set! v j #f) (clear (+ j i)))))
                              (loop (+ i 1) (+ count 1)))
                            (loop (+ i 1) count))))))
              ;; Nursery write barrier: store nursery pairs & closures into a heap vector!
              (define (fill-nursery-vals v)
                (let loop ((i 0))
                  (if (= i (vector-length v))
                      v
                      (begin
                        (vector-set! v i (cons i (lambda (x) (+ x i))))
                        (loop (+ i 1))))))
              (define nv (fill-nursery-vals (make-vector 20 #f)))
              (gc)
              ;; Out-of-bounds vector-set! must throw cleanly WITHOUT re-running prior side effects!
              (define log-v (make-vector 3 0))
              (define (mut-then-oob v)
                (let loop ((i 0))
                  (vector-set! v i (+ (vector-ref v i) 1))
                  (loop (+ i 1))))
              (define err-key (catch #t (lambda () (mut-then-oob log-v) 'ok) (lambda (k . a) k)))
              ;; Negative make-vector must throw out-of-range cleanly from JIT!
              (define (mk-bad n)
                (let loop ((i 0)) (if (< i 1) (make-vector n #t) (loop (+ i 1)))))
              (define mk-err (catch #t (lambda () (mk-bad -5) 'ok) (lambda (k . a) k)))
              (list (sieve 10000)
                    (car (vector-ref nv 17))
                    ((cdr (vector-ref nv 17)) 100)
                    err-key
                    (vector-ref log-v 0) (vector-ref log-v 1) (vector-ref log-v 2)
                    mk-err))
        )", "(1229 17 117 out-of-range 1 1 1 out-of-range)");

        check_eval("jit spectral-norm FP, div/0, exact-zero mul, abs & addn edge cases", R"(
            (begin
              (define (A i j)
                (/ 1.0 (+ (/ (* (+ i j) (+ i j 1)) 2) i 1)))
              (define (eval-av n u v)
                (let loop ((i 0))
                  (if (< i n)
                      (begin
                        (let inner ((j 0) (sum 0.0))
                          (if (< j n)
                              (inner (+ j 1) (+ sum (* (A i j) (vector-ref u j))))
                              (vector-set! v i sum)))
                        (loop (+ i 1))))))
              (define u (make-vector 20 1.0))
              (define v (make-vector 20 0.0))
              (eval-av 20 u v)
              (define (test-div a b) (/ a b))
              (define (test-mul a b) (* a b))
              (define (test-abs x) (abs x))
              (define (test-add5 a b c d e) (+ a b c d e))
              (define (test-add1 x) (+ x))
              ;; Warm up JIT for each helper
              (test-div 1.0 2.0) (test-div 1.0 4.0)
              (test-mul 2.0 3.0) (test-mul 4.0 5.0)
              (test-abs -5) (test-abs -7)
              (test-add5 1 2 3 4 5) (test-add5 1.0 2 3 4 5)
              (test-add1 42) (test-add1 3.5)
              (define div0-err (catch #t (lambda () (test-div 1.0 0) 'ok) (lambda (k . a) k)))
              (define min-fix (- (expt 2 61)))
              (list (> (vector-ref v 0) 2.0)
                    div0-err
                    (test-div 1 2)
                    (exact? (test-mul 0 1.0))
                    (exact? (test-mul 1.0 0))
                    (= (test-mul 0 1.0) 0)
                    (= (test-abs min-fix) (expt 2 61))
                    (= (test-abs -3.5) 3.5)
                    (test-add5 1 2 3 4 5)
                    (= (test-add5 1.5 2 3 4 5) 15.5)
                    (test-add1 99)))
        )", "(#t numerical-overflow 1/2 #t #t #t #t #t 15 #t 99)");

        // Verify JIT toggle (vm().jit_enabled = false prevents JIT compilation and runs cleanly on bytecode VM)
        {
            vm().jit_enabled = false;
            check_eval("jit_enabled = false runs cleanly on bytecode VM", R"(
                (begin
                  (define (nojit-tak x y z)
                    (if (not (< y x))
                        z
                        (nojit-tak (nojit-tak (- x 1) y z)
                                   (nojit-tak (- y 1) z x)
                                   (nojit-tak (- z 1) x y))))
                  (list (nojit-tak 18 12 6) (nojit-tak 18 12 6)))
            )", "(7 7)");
            SCM fn = vm().eval_string("nojit-tak");
            bool not_jitted = is_closure(fn) && is_bytecode(as_obj<ClosureObj>(fn)->bytecode) &&
                              as_obj<BytecodeObj>(as_obj<ClosureObj>(fn)->bytecode)->jit_code == nullptr;
            if (not_jitted) {
                ++g_pass;
            } else {
                ++g_fail;
                std::cerr << "FAIL [jit_enabled = false skips native JIT codegen]\n";
            }
            vm().jit_enabled = true;
        }

        // Regression tests for TeXmacs / Guile 1.8.8 embedding compatibility
        check_eval("posix select with timeout and pipe", R"(
            (let* ((p (pipe))
                   (r (car p))
                   (w (cdr p)))
              (let ((res1 (select (list r) '() '() 0 1000)))
                (display "x" w)
                (force-output w)
                (let ((res2 (select (list r) '() '() 0 10000)))
                  (let ((c (read-char r)))
                    (close-port r)
                    (close-port w)
                    (list (null? (car res1))
                          (= (length (car res2)) 1)
                          (eq? (caar res2) r)
                          (char=? c #\x))))))
        )", "(#t #t #t #t)");

        check_eval("guile 1.8 square brackets are symbols", R"(
            (list (symbol? (quote [))
                  (symbol? (quote ]))
                  (symbol->string (quote [))
                  (symbol->string (quote ])))
        )", "(#t #t \"[\" \"]\")");

        check_eval("cross-module 0-arg CEK closure preserves module env", R"(
            (begin
              (let ((m (resolve-module '(test-cross-mod-begin))))
                (module-use! m (resolve-interface '(guile)))
                (eval '(begin
                         (define priv-flag 42)
                         (define-macro (id-mac x) x)
                         (define (get-flag)
                           "docstring triggers ContKind::Begin"
                           (id-mac priv-flag))
                         (export get-flag))
                      m)
                (let ((fn (module-ref m 'get-flag)))
                  (fn))))
        )", "42");

        {
            SmobTypeInfo info;
            info.name = "test-hash-smob";
            info.equalp = [](SCM a, SCM b) -> SCM {
                return SCM::from_bool(as_obj<SmobObj>(a)->word1 == as_obj<SmobObj>(b)->word1);
            };
            size_t tag = vm().make_smob_type(info);
            SCM s1 = vm().heap().alloc_scm<SmobObj>(tag);
            SCM s2 = vm().heap().alloc_scm<SmobObj>(tag);
            as_obj<SmobObj>(s1)->word1 = 777;
            as_obj<SmobObj>(s2)->word1 = 777;
            vm().define("test-smob-1", s1);
            vm().define("test-smob-2", s2);
            check_eval("SMOB equal? implies identical hash", R"(
                (list (equal? test-smob-1 test-smob-2)
                      (= (hash test-smob-1 1234567) (hash test-smob-2 1234567)))
            )", "(#t #t)");
        }

        check_eval("nested named-let inside outer named-let tail-call arg", R"(
            (let ((f (lambda (n)
                       (let outer ((i 0) (acc 0))
                         (if (>= i n)
                             acc
                             (outer (+ i 1)
                                    (let inner ((j 0) (s acc))
                                      (if (>= j i) s (inner (+ j 1) (+ s 1))))))))))
              (list (f 5) (f 10)))
        )", "(10 45)");

        check_eval("deeply nested list printing exceeds 200 levels", R"(
            (let loop ((n 300) (x "leaf"))
              (if (= n 0)
                  (let ((s (call-with-output-string (lambda (p) (write x p)))))
                    (number? (string-contains s "\"leaf\"")))
                  (loop (- n 1) (list x))))
        )", "#t");
    }

    // ------------------------------------------------------------------------
    // Comprehensive Portable BigInt / BigRat Stress Tests (Zero-GMP Backend)
    // ------------------------------------------------------------------------
    {
        auto check_true = [](const char* name, bool cond) {
            if (cond) {
                ++g_pass;
            } else {
                ++g_fail;
                std::cerr << "FAIL [" << name << "]\n";
            }
        };

        // Deterministic PRNG for reproducible multi-limb numbers
        uint64_t rng = 0x9e3779b97f4a7c15ULL;
        auto next_u64 = [&]() -> uint64_t {
            rng ^= rng >> 12;
            rng ^= rng << 25;
            rng ^= rng >> 27;
            return rng * 2685821657736338717ULL;
        };
        auto rand_bigint = [&](size_t limbs, bool neg = false) -> BigInt {
            BigInt x;
            if (limbs == 0) return x;
            uint64_t* p = x.alloc_uninit(limbs);
            for (size_t i = 0; i < limbs; ++i) p[i] = next_u64();
            if (p[limbs - 1] == 0) p[limbs - 1] = 1;
            x.set_size_and_normalize(limbs, neg);
            return x;
        };
        auto all_ones = [](size_t bits) -> BigInt {
            return BigInt::sub(BigInt::mul_2exp(BigInt(int64_t(1)), bits), BigInt(int64_t(1)));
        };

        // 1. Worst-case all-ones squaring & multiplication across EVERY tier & FFT precision boundary
        //    (2^k - 1)^2 == 2^(2k) - 2^(k+1) + 1
        {
            const size_t ks[] = {
                64, 128, 256, 1792, 1856, 2432, 7040, 8960, 12288,
                16384, 32768, 65536, 131072, 262144, 524288, 1048576, 1500000
            };
            bool ok = true;
            for (size_t k : ks) {
                BigInt a = all_ones(k);
                BigInt sq = BigInt::sqr(a);
                BigInt expected = BigInt::add(
                    BigInt::sub(BigInt::mul_2exp(BigInt(int64_t(1)), 2 * k),
                                BigInt::mul_2exp(BigInt(int64_t(1)), k + 1)),
                    BigInt(int64_t(1)));
                if (BigInt::cmp(sq, expected) != 0) {
                    std::cerr << "All-ones sqr mismatch at k=" << k << "\n";
                    ok = false;
                    break;
                }
                if (k <= 524288) {
                    BigInt b = all_ones(k + 37);
                    BigInt pr = BigInt::mul(a, b);
                    BigInt exp2 = BigInt::add(
                        BigInt::sub(
                            BigInt::sub(BigInt::mul_2exp(BigInt(int64_t(1)), 2 * k + 37),
                                        BigInt::mul_2exp(BigInt(int64_t(1)), k)),
                            BigInt::mul_2exp(BigInt(int64_t(1)), k + 37)),
                        BigInt(int64_t(1)));
                    if (BigInt::cmp(pr, exp2) != 0) {
                        std::cerr << "All-ones mul mismatch at k=" << k << "\n";
                        ok = false;
                        break;
                    }
                }
            }
            check_true("BigInt all-ones mul/sqr across Schoolbook/Karatsuba/Toom3/FFT16/15/14", ok);
        }

        // 2. Random multiplication distributivity & sqr == mul across all tier boundaries
        {
            const size_t sizes[] = {1, 2, 3, 4, 5, 7, 8, 15, 16, 27, 28, 29, 37, 38, 39,
                                    64, 109, 110, 111, 139, 140, 141, 191, 192, 193, 256, 512, 1024};
            bool ok = true;
            for (size_t n : sizes) {
                BigInt a = rand_bigint(n);
                BigInt b = rand_bigint(n);
                BigInt c = rand_bigint(std::max<size_t>(1, n / 2 + 1));
                if (BigInt::cmp(BigInt::sqr(a), BigInt::mul(a, a)) != 0) { ok = false; break; }
                if (BigInt::cmp(BigInt::mul(a, b), BigInt::mul(b, a)) != 0) { ok = false; break; }
                BigInt lhs = BigInt::mul(BigInt::add(a, b), c);
                BigInt rhs = BigInt::add(BigInt::mul(a, c), BigInt::mul(b, c));
                if (BigInt::cmp(lhs, rhs) != 0) { ok = false; break; }
            }
            check_true("BigInt random mul/sqr distributivity across all thresholds", ok);
        }

        // 3. Division across 1-limb GM, Knuth D 3by2, Burnikel-Ziegler, and Newton-Raphson Barrett
        {
            const size_t dsizes[] = {1, 2, 3, 4, 8, 32, 63, 64, 65, 128, 192, 256, 512, 1535, 1536, 1537, 2048, 4096};
            bool ok = true;
            for (size_t nb : dsizes) {
                BigInt b = rand_bigint(nb);
                BigInt a = rand_bigint(nb * 2 + (nb % 7));
                BigInt q, r;
                BigInt::tdiv_qr(a, b, q, r);
                BigInt check = BigInt::add(BigInt::mul(q, b), r);
                if (BigInt::cmp(check, a) != 0 || r.is_neg() || BigInt::cmp_abs(r, b) >= 0) {
                    std::cerr << "Division identity failed at nb=" << nb << "\n";
                    ok = false;
                    break;
                }
                // Edge case: all-ones divisor and power-of-2 divisor (Newton reciprocal boundary!)
                BigInt b_ones = all_ones(nb * 64);
                BigInt::tdiv_qr(a, b_ones, q, r);
                if (BigInt::cmp(BigInt::add(BigInt::mul(q, b_ones), r), a) != 0 ||
                    BigInt::cmp_abs(r, b_ones) >= 0) {
                    std::cerr << "All-ones divisor failed at nb=" << nb << "\n";
                    ok = false;
                    break;
                }
                BigInt b_p2 = BigInt::mul_2exp(BigInt(int64_t(1)), nb * 64 - 1);
                BigInt::tdiv_qr(a, b_p2, q, r);
                if (BigInt::cmp(BigInt::add(BigInt::mul(q, b_p2), r), a) != 0 ||
                    BigInt::cmp_abs(r, b_p2) >= 0) {
                    std::cerr << "Power-of-2 divisor failed at nb=" << nb << "\n";
                    ok = false;
                    break;
                }
                if (nb <= 256) {
                    BigInt prod = BigInt::mul(q, b);
                    if (BigInt::cmp(BigInt::divexact(prod, b), q) != 0) {
                        std::cerr << "divexact failed at nb=" << nb << "\n";
                        ok = false;
                        break;
                    }
                }
            }
            check_true("BigInt tdiv_qr/divexact across GM/KnuthD/BZ/Barrett + edge divisors", ok);
        }

        // 4. GCD (1-limb, Lehmer64, Lehmer128, Half-GCD), LCM, modinv, powm (odd & even moduli)
        {
            bool ok = true;
            const size_t gsizes[] = {1, 2, 8, 16, 48, 64, 128, 300, 600};
            for (size_t n : gsizes) {
                BigInt g = rand_bigint(std::max<size_t>(1, n / 3));
                BigInt u = rand_bigint(n);
                BigInt v = rand_bigint(n);
                BigInt gu = BigInt::mul(g, u);
                BigInt gv = BigInt::mul(g, v);
                BigInt got = BigInt::gcd(gu, gv);
                BigInt g_uv = BigInt::gcd(u, v);
                if (BigInt::cmp(got, BigInt::mul(g, g_uv)) != 0) {
                    std::cerr << "GCD homogeneity failed at n=" << n << "\n";
                    ok = false;
                    break;
                }
            }
            // modinv + powm (odd, even, power-of-2, negative exponent)
            for (int trial = 0; trial < 8 && ok; ++trial) {
                BigInt m = rand_bigint(trial < 4 ? 16 : 32);
                if (trial % 2 == 0) {
                    // Make odd
                    if (!BigInt::tstbit(m, 0)) m = BigInt::add_ui(m, 1);
                } else {
                    // Make even (multiple of 2^13)
                    m = BigInt::mul_2exp(m, 13);
                }
                BigInt a = rand_bigint(16);
                while (BigInt::cmp(BigInt::gcd(a, m), BigInt(int64_t(1))) != 0) {
                    a = BigInt::add_ui(a, 1);
                }
                BigInt inv;
                if (!BigInt::modinv(a, m, inv) ||
                    BigInt::cmp(BigInt::mod(BigInt::mul(a, inv), m), BigInt(int64_t(1))) != 0) {
                    std::cerr << "modinv failed trial=" << trial << "\n";
                    ok = false;
                    break;
                }
                BigInt e(int64_t(17 + trial * 13));
                BigInt p_pos = BigInt::powm(a, e, m);
                BigInt p_inv = BigInt::powm(inv, e, m);
                if (BigInt::cmp(BigInt::mod(BigInt::mul(p_pos, p_inv), m), BigInt(int64_t(1))) != 0) {
                    std::cerr << "powm(a,e)*powm(inv,e) != 1 trial=" << trial << "\n";
                    ok = false;
                    break;
                }
            }
            check_true("BigInt gcd/modinv/powm (Lehmer/HGCD, odd & even CRT moduli)", ok);
        }

        // 5. Base conversion round-trip across ALL 35 radices (2..36) at small, medium, large sizes
        {
            bool ok = true;
            BigInt vals[3] = { rand_bigint(3), rand_bigint(40), rand_bigint(300) };
            for (const BigInt& x : vals) {
                for (int r = 2; r <= 36; ++r) {
                    std::string s = BigInt::to_string(x, r);
                    BigInt parsed;
                    if (!BigInt::from_string_unsigned(s, r, parsed) || BigInt::cmp(parsed, x) != 0) {
                        std::cerr << "Base round-trip failed radix=" << r << " size=" << x.size() << "\n";
                        ok = false;
                        break;
                    }
                }
                if (!ok) break;
            }
            check_true("BigInt to_string/from_string round-trip across all radices 2..36", ok);
        }

        // 6. Exact IEEE-754 round-to-nearest-even to_double_exact + signed two's-complement bitwise
        {
            bool ok = true;
            // Tie-to-even at 53-bit boundary:
            // 2^53 + 1 -> rounds down to 2^53 (even)
            // 2^53 + 3 -> rounds up to 2^53 + 4 (even)
            BigInt base = BigInt::mul_2exp(BigInt(int64_t(1)), 53);
            double d1 = BigInt::to_double_exact(BigInt::add_ui(base, 1));
            double d2 = BigInt::to_double_exact(BigInt::add_ui(base, 3));
            double d3 = BigInt::to_double_exact(BigInt::neg(BigInt::add_ui(base, 3)));
            if (d1 != 9007199254740992.0 || d2 != 9007199254740996.0 || d3 != -9007199254740996.0) ok = false;
            // Overflow to +inf / -inf
            BigInt huge = BigInt::mul_2exp(BigInt(int64_t(1)), 1024);
            if (!std::isinf(BigInt::to_double_exact(huge)) || BigInt::to_double_exact(huge) <= 0) ok = false;
            if (!std::isinf(BigInt::to_double_exact(BigInt::neg(huge))) || BigInt::to_double_exact(BigInt::neg(huge)) >= 0) ok = false;

            // De Morgan laws on negative multi-limb integers: ~(a & b) == (~a) | (~b), ~(a | b) == (~a) & (~b)
            BigInt x = rand_bigint(10, true);
            BigInt y = rand_bigint(7, false);
            if (BigInt::cmp(BigInt::bit_not(BigInt::bit_and(x, y)),
                            BigInt::bit_ior(BigInt::bit_not(x), BigInt::bit_not(y))) != 0) ok = false;
            if (BigInt::cmp(BigInt::bit_not(BigInt::bit_ior(x, y)),
                            BigInt::bit_and(BigInt::bit_not(x), BigInt::bit_not(y))) != 0) ok = false;
            if (BigInt::cmp(BigInt::bit_xor(BigInt::bit_xor(x, y), y), x) != 0) ok = false;

            // BigRat exactness
            BigRat r1(rand_bigint(6, true), rand_bigint(5, false));
            BigRat r2(rand_bigint(5, false), rand_bigint(6, false));
            BigRat sum = BigRat::add(r1, r2);
            BigRat diff = BigRat::sub(sum, r2);
            if (BigRat::cmp(diff, r1) != 0) ok = false;
            BigRat prod = BigRat::mul(r1, r2);
            BigRat quot = BigRat::div(prod, r2);
            if (BigRat::cmp(quot, r1) != 0) ok = false;

            check_true("BigInt to_double_exact ties-to-even + two's-complement bitwise + BigRat", ok);
        }
    }

    // ---- Unified Bytecode + JIT GC Stress Tests ----
    {
        // 1. JIT OP_VEC_SET young-gen write barrier + Minor/Major GC mid-JIT
        check_eval("Unified GC: JIT vector-set! write barrier across minor+major GC",
            "(let ((v (make-vector 256 #f))) "
            "  (define (fill-and-churn n) "
            "    (let loop ((i 0)) "
            "      (if (< i n) "
            "          (let* ((p (cons i (+ i 1000))) "
            "                 (r (+ 0.5 i)) "
            "                 (f (lambda (x) (+ x i)))) "
            "            (if (< i 256) (vector-set! v i (cons p (cons r f)))) "
            "            (loop (+ i 1))) "
            "          #t))) "
            "  (fill-and-churn 200000) "
            "  (gc) "
            "  (let check ((i 0) (ok #t)) "
            "    (if (= i 256) ok "
            "        (let* ((e (vector-ref v i)) "
            "               (p (car e)) "
            "               (r (cadr e)) "
            "               (f (cddr e))) "
            "          (check (+ i 1) "
            "                 (and ok (= (car p) i) (= (cdr p) (+ i 1000)) "
            "                      (= r (+ 0.5 i)) (= (f 10) (+ 10 i))))))))",
            "#t");

        // 2. Escaping JIT CompactClosure introspection + procedure-properties + jit_epoch invalidation
        check_eval("Unified GC: JIT CompactClosure introspection & jit_epoch invalidation",
            "(begin "
            "  (define ugc-bump-g (lambda (x) (+ x 1))) "
            "  (define (ugc-make-adder n) "
            "    (let loop ((i 0) (acc (cons n 0.25))) "
            "      (if (< i 50000) "
            "          (loop (+ i 1) (cons n 0.25)) "
            "          (lambda (y) (+ (ugc-bump-g y) (car acc)))))) "
            "  (let ((f (ugc-make-adder 40))) "
            "    (let ((r1 (f 1)) "
            "          (src (procedure-source f)) "
            "          (th (thunk? f))) "
            "      (set-procedure-property! f 'tag 'compact-ok) "
            "      (gc) "
            "      (let ((prop (procedure-property f 'tag))) "
            "        (set! ugc-bump-g (lambda (x) (+ x 10))) "
            "        (let ((r2 (f 1))) "
            "          (list r1 r2 th (pair? src) prop))))))",
            "(42 51 #f #t compact-ok)");

        // 3. JIT live set > 4 MB (exceeds old 2 MB JitNursery limit without bailing out!)
        check_eval("Unified GC: JIT live list > 6 MB survives Minor+Major GC",
            "(let () "
            "  (define (build-big n) "
            "    (let loop ((i 0) (acc '())) "
            "      (if (= i n) acc (loop (+ i 1) (cons i acc))))) "
            "  (define (sum-list lst) "
            "    (let loop ((xs lst) (s 0)) "
            "      (if (null? xs) s (loop (cdr xs) (+ s (car xs)))))) "
            "  (let ((big (build-big 200000))) "
            "    (gc) "
            "    (list (length big) (sum-list big))))",
            "(200000 19999900000)");

        // 4. Bytecode <-> JIT shared young generation + GC triggered inside JIT callee
        check_eval("Unified GC: Bytecode young objects & active_cl survive GC inside JIT callee",
            "(let () "
            "  (define (jit-churn n) "
            "    (let loop ((i 0) (acc '())) "
            "      (if (= i n) (car acc) (loop (+ i 1) (cons i '()))))) "
            "  (define (bc-outer k) "
            "    (let* ((young-pair (cons k (+ k 1))) "
            "           (young-fn (lambda (z) (+ z (car young-pair) (cdr young-pair))))) "
            "      (let ((c (jit-churn 150000))) "
            "        (list c (car young-pair) (cdr young-pair) (young-fn 5))))) "
            "  (bc-outer 10))",
            "(149999 10 11 26)");

        // 5. Immix hole recycling: 1 survivor every 200 garbage pairs across Major GCs
        check_eval("Unified GC: Immix hole recycling preserves sparse survivors",
            "(let ((v (make-vector 1000 #f))) "
            "  (let loop ((i 0)) "
            "    (if (< i 200000) "
            "        (let ((p (cons i (* i 2)))) "
            "          (if (= (remainder i 200) 0) "
            "              (vector-set! v (quotient i 200) p)) "
            "          (loop (+ i 1))) "
            "        #t)) "
            "  (gc) "
            "  (let churn ((j 0)) "
            "    (if (< j 100000) (begin (cons j j) (churn (+ j 1))))) "
            "  (gc) "
            "  (let check ((k 0) (ok #t)) "
            "    (if (= k 1000) ok "
            "        (let ((p (vector-ref v k))) "
            "          (check (+ k 1) (and ok (= (car p) (* k 200)) (= (cdr p) (* k 400))))))))",
            "#t");

        // 6. Unified gc-stats & gc-live-object-stats accounting across JIT allocations
        check_eval("Unified GC: gc-stats tracks JIT allocations & collections",
            "(let* ((s0 (gc-stats)) "
            "       (gc0 (cdr (assq 'gc-times s0))) "
            "       (tot0 (cdr (assq 'total-cells-allocated s0)))) "
            "  (define (alloc-loop n) "
            "    (let loop ((i 0) (p '())) "
            "      (if (= i n) p (loop (+ i 1) (cons i 0.5))))) "
            "  (let ((res (alloc-loop 250000))) "
            "    (let* ((s1 (gc-stats)) "
            "           (gc1 (cdr (assq 'gc-times s1))) "
            "           (tot1 (cdr (assq 'total-cells-allocated s1))) "
            "           (live (gc-live-object-stats))) "
            "      (and (> gc1 gc0) "
            "           (> (- tot1 tot0) 100000) "
            "           (= (car res) 249999) "
            "           (pair? (assoc \"pair\" live))))))",
            "#t");
    }

    // ---- Systemic Regression Suite: JIT Side-Effect Safety, Exact-then-Inexact,
    //      Special-Form Shadowing, Host VM::define Invalidation, select, sigaction ----
    {
        // 1. Host-side VM::define rebinding a hot JIT callee must invalidate JIT cache
        vm().eval_string(
            "(define (host-rebind-callee x) (+ x 1)) "
            "(define (host-rebind-caller n) "
            "  (let loop ((i 0) (acc 0)) "
            "    (if (= i n) acc (loop (+ i 1) (+ acc (host-rebind-callee i))))))");
        check_eval("Host rebind warmup (JIT compiles caller+callee)", "(host-rebind-caller 50)", "1275");
        // Rebind host-rebind-callee from C++ host via VM::define!
        SCM new_callee = vm().eval_string("(lambda (x) (+ x 10))");
        vm().define("host-rebind-callee", new_callee);
        check_eval("Host VM::define invalidates hot JIT direct call", "(host-rebind-caller 50)", "1725");

        // 2. Side-effecting JIT functions must NEVER re-execute side effects on slow-path/error
        check_eval("JIT side-effect safety: unary (+ x) with rational, even?/odd? with bignum, eq? with keywords, car error",
            "(begin "
            "  (define se-c (vector 0)) "
            "  (define (se-unary x) (vector-set! se-c 0 (+ (vector-ref se-c 0) 1)) (+ x)) "
            "  (define (se-even x) (vector-set! se-c 0 (+ (vector-ref se-c 0) 1)) (even? x)) "
            "  (define (se-eq a b) (vector-set! se-c 0 (+ (vector-ref se-c 0) 1)) (eq? a b)) "
            "  (define (se-car x) (vector-set! se-c 0 (+ (vector-ref se-c 0) 1)) (car x)) "
            "  (let loop ((i 0)) "
            "    (if (< i 40) (begin "
            "      (se-unary 1) (se-even 2) (se-eq 'a 'a) (se-car '(1 . 2)) "
            "      (loop (+ i 1))))) "
            "  (let* ((r1 (se-unary 1/3)) "
            "         (c1 (vector-ref se-c 0)) "
            "         (r2 (se-even (expt 2 80))) "
            "         (c2 (vector-ref se-c 0)) "
            "         (r3 (se-eq #:foo #:foo)) "
            "         (c3 (vector-ref se-c 0)) "
            "         (r4 (catch 'wrong-type-arg (lambda () (se-car 42)) (lambda _ 'caught))) "
            "         (c4 (vector-ref se-c 0))) "
            "    (list r1 c1 r2 c2 r3 c3 r4 c4)))",
            "(1/3 161 #t 162 #t 163 caught 164)");

        // 3. Exact-then-inexact OP_ADDN semantics (3-arg and 4-arg) in hot JIT
        check_eval("JIT OP_ADDN exact-then-inexact left-to-right semantics",
            "(begin "
            "  (define (sum3 a b c) (+ a b c)) "
            "  (define (sum4 a b c d) (+ a b c d)) "
            "  (let loop ((i 0)) "
            "    (if (< i 40) (begin (sum3 1 2 0.5) (sum4 1 2 3 0.25) (loop (+ i 1))))) "
            "  (list (sum3 9007199254740993 -9007199254740992 0.5) "
            "        (sum4 9007199254740993 -9007199254740992 2 0.25)))",
            "(1.5 3.25)");

        // 4. Lexical shadowing of special forms across cold CEK & warm bytecode
        check_eval("Lexical shadowing of quote, set!, quasiquote, unquote in bytecode prescan",
            "(begin "
            "  (define (test-shadow-quote) "
            "    (let ((x 0) (quote (lambda (v) v))) "
            "      (let ((get-x (lambda () x))) "
            "        (quote (set! x 7)) "
            "        (get-x)))) "
            "  (define (test-shadow-set) "
            "    (let ((x 10) (set! (lambda (a b) (+ a b)))) "
            "      (let ((get-x (lambda () x))) "
            "        (list (set! x 5) (get-x))))) "
            "  (define (test-shadow-qq) "
            "    (let ((x 0) (quasiquote (lambda (v) v))) "
            "      (let ((get-x (lambda () x))) "
            "        (quasiquote (set! x 9)) "
            "        (get-x)))) "
            "  (list (test-shadow-quote) (test-shadow-quote) "
            "        (test-shadow-set) (test-shadow-set) "
            "        (test-shadow-qq) (test-shadow-qq)))",
            "(7 7 (15 10) (15 10) 9 9)");

        // 5. select() buffered userspace input on pipe port
        check_eval("POSIX select reports buffered pipe port as ready",
            "(let* ((p (pipe)) (in (car p)) (out (cdr p))) "
            "  (display \"xy\" out) (force-output out) "
            "  (let* ((c1 (read-char in)) "
            "         (cr (char-ready? in)) "
            "         (sel (length (car (select (list in) '() '() 0)))) "
            "         (c2 (read-char in))) "
            "    (close-port out) (close-port in) "
            "    (list c1 cr sel c2)))",
            "(#\\x #t 1 #\\y)");

        // 6. sigaction stores, queries, delivers, and restores Scheme handlers
        check_eval("POSIX sigaction install, query, deliver via raise, and restore",
            "(let ((hit 0)) "
            "  (define (h sig) (set! hit sig)) "
            "  (dynamic-wind "
            "    (lambda () (sigaction SIGUSR1 h)) "
            "    (lambda () "
            "      (let ((same (eq? h (car (sigaction SIGUSR1))))) "
            "        (raise SIGUSR1) "
            "        (list same (= hit SIGUSR1)))) "
            "    (lambda () (sigaction SIGUSR1 #f))))",
            "(#t #t)");

        // 7. Cross-function JIT side-effect safety in BOTH directions:
        //    (a) side-effecting caller -> pre-warmed pure bailout-capable callee
        //    (b) pure caller -> pre-warmed side-effecting callee -> then bailout op
        check_eval("JIT cross-function side-effect safety (both caller->callee and callee->caller)",
            "(begin "
            "  (define (xf-unary x) (+ x)) "
            "  (do ((i 0 (+ i 1))) ((= i 40)) (xf-unary 0)) "
            "  (define (xf-tick! c x) (vector-set! c 0 (+ (vector-ref c 0) 1)) (xf-unary x)) "
            "  (define c1 (vector 0)) "
            "  (do ((i 0 (+ i 1))) ((= i 40)) (xf-tick! c1 0)) "
            "  (define r1 (xf-tick! c1 1/3)) "
            "  (define n1 (vector-ref c1 0)) "
            "  (define (xf-bump! c) (vector-set! c 0 (+ (vector-ref c 0) 1)) 0) "
            "  (define c2 (vector 0)) "
            "  (do ((i 0 (+ i 1))) ((= i 40)) (xf-bump! c2)) "
            "  (define (xf-wrap c x) (xf-bump! c) (+ x)) "
            "  (do ((i 0 (+ i 1))) ((= i 40)) (xf-wrap c2 0)) "
            "  (define r2 (xf-wrap c2 1/3)) "
            "  (define n2 (vector-ref c2 0)) "
            "  (list r1 n1 r2 n2))",
            "(1/3 41 1/3 81)");

        // 8. GOOPS primitive-generic dispatch on unary & binary ops inside side-effecting JIT
        check_eval("JIT side-effect slow-op dispatches GOOPS primitive generics (+ unary/binary, <)",
            "(begin "
            "  (use-modules (oop goops)) "
            "  (define-class <jit-goops-box> ()) "
            "  (define-method (+ (x <jit-goops-box>)) 73) "
            "  (define-method (+ (x <jit-goops-box>) (y <integer>)) (+ 100 y)) "
            "  (define-method (< (x <jit-goops-box>) (y <integer>)) (< 50 y)) "
            "  (define (jg-fn cell x) (vector-set! cell 0 1) (list (+ x) (+ x 5) (< x 60))) "
            "  (define cell (vector 0)) "
            "  (define (jg-u cell x) (vector-set! cell 0 1) (+ x)) "
            "  (define (jg-b cell x) (vector-set! cell 0 1) (+ x 5)) "
            "  (define (jg-lt cell x) (vector-set! cell 0 1) (< x 60)) "
            "  (do ((i 0 (+ i 1))) ((= i 40)) (jg-u cell 0) (jg-b cell 0) (jg-lt cell 0)) "
            "  (let ((o (make <jit-goops-box>))) "
            "    (list (jg-u cell o) (jg-b cell o) (jg-lt cell o))))",
            "(73 105 #t)");

        // 9. Internal define shadowing special forms (quote, letrec, lambda)
        check_eval("Internal define shadowing quote, letrec, lambda across cold & warm bytecode",
            "(begin "
            "  (define (id-quote) "
            "    (let ((x 0)) "
            "      (define (quote v) v) "
            "      (let ((read-x (lambda () x))) "
            "        (quote (set! x 1)) "
            "        (read-x)))) "
            "  (define (id-shadow-letrec) "
            "    (let ((letrec (lambda args 'bad)) (lambda (lambda args 'bad))) "
            "      (define (f y) (+ y 1)) "
            "      (f 41))) "
            "  (list (id-quote) (id-quote) (id-shadow-letrec) (id-shadow-letrec)))",
            "(1 1 42 42)");

        // 10. make-stack narrowing (inner/outer numeric & procedure cuts + empty -> #f)
        check_eval("make-stack cuts frames and returns #f when narrowed to empty",
            "(begin "
            "  (debug-enable 'debug) "
            "  (define (ms-inspect k) "
            "    (let* ((full (make-stack k)) "
            "           (d (stack-length full)) "
            "           (sub (if (> d 1) (make-stack k 1) #f))) "
            "      (list (> d 1) (not (make-stack k d)) "
            "            (= (stack-length sub) (- d 1)) "
            "            (not (make-stack full 0 d))))) "
            "  (let ((res (car (identity (list (call-with-current-continuation ms-inspect)))))) "
            "    (debug-disable 'debug) "
            "    res))",
            "(#t #t #t #t)");

        // 11. select preserves vector vs list return collection types independently
        check_eval("POSIX select preserves vector and list collection types",
            "(list (select #() #() #() 0) (select '() #() '() 0))",
            "((#() #() #()) (() #() ()))");

        // 12. Async signal delivery during Scheme compute loop (kill + spin)
        check_eval("POSIX sigaction async signal delivery during Scheme computation",
            "(let ((rec 0)) "
            "  (define (h sig) (set! rec (+ rec 1))) "
            "  (dynamic-wind "
            "    (lambda () (sigaction SIGUSR1 h)) "
            "    (lambda () "
            "      (kill (getpid) SIGUSR1) "
            "      (do ((i 0 (+ i 1))) ((or (> rec 0) (= i 2000)))) "
            "      rec) "
            "    (lambda () (sigaction SIGUSR1 #f))))",
            "1");

        // 13. JIT non-tail indirect callback must execute ONCE even if followed by bailout
        check_eval("JIT non-tail indirect callback executes once on subsequent bailout",
            "(begin "
            "  (define (cb-apply fn x) (fn) (+ x)) "
            "  (define cb-c (vector 0)) "
            "  (define (cb-inc) (vector-set! cb-c 0 (+ (vector-ref cb-c 0) 1)) 0) "
            "  (do ((i 0 (+ i 1))) ((= i 80)) (cb-apply cb-inc 0)) "
            "  (let* ((before (vector-ref cb-c 0)) "
            "         (res (cb-apply cb-inc 1/3)) "
            "         (after (vector-ref cb-c 0))) "
            "    (list before res after)))",
            "(80 1/3 81)");

        // 14. GOOPS method invoked from JIT slow-op rebinding a guarded global callee
        check_eval("JIT GOOPS slow-op rebinding a guarded global callee invokes new binding",
            "(begin "
            "  (use-modules (oop goops)) "
            "  (define (gr-leaf x) (+ x 1)) "
            "  (define-class <gr-sample> ()) "
            "  (define-method (+ (x <gr-sample>)) "
            "    (set! gr-leaf (lambda (x) (+ x 10))) "
            "    73) "
            "  (define (gr-caller cell x) "
            "    (vector-set! cell 0 0) "
            "    (+ x) "
            "    (gr-leaf 2)) "
            "  (define gr-cell (vector 0)) "
            "  (do ((i 0 (+ i 1))) ((= i 40)) (gr-caller gr-cell 0)) "
            "  (list (gr-caller gr-cell (make <gr-sample>)) (gr-leaf 2)))",
            "(12 12)");

        // 15. procedure-source roundtrip after compilation of procedure with internal defines
        check_eval("procedure-source write/read roundtrip stays clean after compilation",
            "(begin "
            "  (define (ps-inc x) (define (add-one y) (+ y 1)) (add-one x)) "
            "  (ps-inc 1) (ps-inc 1) "
            "  (let ((src (procedure-source ps-inc))) "
            "    (and (pair? src) "
            "         (equal? src (call-with-input-string "
            "                       (call-with-output-string (lambda (p) (write src p))) read)))))",
            "#t");

        // 16. Named let parameter shadowing loop name & letrec/lambda shadowing
        check_eval("Named let parameter shadowing & letrec/lambda shadowing",
            "(begin "
            "  (define (nl-shadow) (let loop ((loop 5)) loop)) "
            "  (define (nl-letrec-shadow) "
            "    (let ((letrec 0) (lambda 0)) "
            "      (let loop ((n 2)) (if (zero? n) 0 (+ 1 (loop (- n 1))))))) "
            "  (list (nl-shadow) (nl-shadow) (nl-letrec-shadow) (nl-letrec-shadow)))",
            "(5 5 2 2)");

        // 17. make-stack missing procedure inner/outer cuts return #f
        check_eval("make-stack inner/outer cut by absent procedure returns #f",
            "(begin "
            "  (debug-enable 'debug) "
            "  (define (ms-absent) #f) "
            "  (define (ms-probe k) "
            "    (let ((s (make-stack k))) "
            "      (list (stack? s) (not (make-stack k ms-absent)) (not (make-stack k 0 ms-absent))))) "
            "  (let ((r (car (identity (list (call-with-current-continuation ms-probe)))))) "
            "    (debug-disable 'debug) r))",
            "(#t #t #t)");

        // 18. call-with-blocked-asyncs defers signal delivery; call-with-unblocked-asyncs delivers
        check_eval("call-with-blocked-asyncs defers signal until unblocked",
            "(let ((hits 0) (during -1) (nested -1)) "
            "  (define (h sig) (set! hits (+ hits 1))) "
            "  (dynamic-wind "
            "    (lambda () (sigaction SIGUSR1 h)) "
            "    (lambda () "
            "      (call-with-blocked-asyncs "
            "        (lambda () "
            "          (kill (getpid) SIGUSR1) "
            "          (do ((i 0 (+ i 1))) ((= i 200))) "
            "          (set! during hits) "
            "          (call-with-unblocked-asyncs "
            "            (lambda () (set! nested hits))))) "
            "      (list during nested hits)) "
            "    (lambda () (sigaction SIGUSR1 #f))))",
            "(0 1 1)");

        // 19. read-char delivers pending signal on EINTR (allows handler throw out of read-char)
        check_eval("read-char delivers SIGALRM handler on EINTR instead of silently retrying",
            "(let* ((p (pipe)) (in (car p)) (out (cdr p))) "
            "  (dynamic-wind "
            "    (lambda () (sigaction SIGALRM (lambda (s) (throw 'got-alarm)))) "
            "    (lambda () "
            "      (catch 'got-alarm "
            "        (lambda () (alarm 1) (read-char in) 'no-alarm) "
            "        (lambda (k . args) (list k (char-ready? in))))) "
            "    (lambda () (alarm 0) (sigaction SIGALRM #f) (close-port out) (close-port in))))",
            "(got-alarm #f)");

        // 20. close-port propagates flush error (EPIPE) and leaves file port open; soft port retries cleanly
        check_eval("close-port propagates buffered flush system-error and leaves port open",
            "(let* ((p (pipe)) (in (car p)) (out (cdr p))) "
            "  (dynamic-wind "
            "    (lambda () (sigaction SIGPIPE SIG_IGN)) "
            "    (lambda () "
            "      (close-port in) "
            "      (display \"hello\" out) "
            "      (let ((res (catch 'system-error "
            "                   (lambda () (close-port out) 'no-error) "
            "                   (lambda (k . args) k)))) "
            "        (list res (port-closed? out)))) "
            "    (lambda () (sigaction SIGPIPE #f))))",
            "(system-error #f)");

        // 21. Weak containers & GC non-self-pinning: head_ vectors, weak hashes + externally-held handle
        check_eval("GC weak containers reclaim head_/slab objects and preserve externally-held handle",
            "(begin "
            "  (use-modules (ice-9 weak-vector)) "
            "  (let ((wv (make-weak-vector 200 #f)) "
            "        (wk (make-weak-key-hash-table 61)) "
            "        (live-k (string-copy \"lk\")) "
            "        (ext-h #f)) "
            "    (do ((i 0 (+ i 1))) ((= i 200)) "
            "      (vector-set! wv i (make-vector 1 i)) "
            "      (hashq-set! wk (make-vector 1 i) (make-vector 1 i))) "
            "    (hashq-set! wk live-k (list (string-copy \"ephem\"))) "
            "    (set! ext-h (hashq-create-handle! wk (string-copy \"hk\") (string-copy \"hv\"))) "
            "    (gc) "
            "    (let ((alive 0) "
            "          (wk-cnt (hash-fold (lambda (k v a) (+ a 1)) 0 wk))) "
            "      (do ((i 0 (+ i 1))) ((= i 200)) (if (vector-ref wv i) (set! alive (+ alive 1)))) "
            "      (list (<= alive 2) (and (>= wk-cnt 2) (<= wk-cnt 4)) "
            "            (car (hashq-ref wk live-k)) (car ext-h) (cdr ext-h)))))",
            "(#t #t \"ephem\" \"hk\" \"hv\")");

        // 22. JIT operator snapshot across argument GOOPS rebind + tail callback non-replay
        check_eval("JIT operator snapshot & tail callback non-replay",
            "(begin "
            "  (use-modules (oop goops)) "
            "  (define snap-sel (vector #f)) "
            "  (define (snap-leaf n) (+ n 1)) "
            "  (define-class <snap-sample> ()) "
            "  (define-method (+ (x <snap-sample>)) "
            "    (if (vector-ref snap-sel 0) (set! snap-leaf (lambda (n) (+ n 10)))) 5) "
            "  (define (snap-run f x) ((begin (vector-set! f 0 #t) snap-leaf) (+ x))) "
            "  (do ((i 0 (+ i 1))) ((= i 40)) (snap-run snap-sel 0)) "
            "  (vector-set! snap-sel 0 #f) "
            "  (define r-snap (snap-run snap-sel (make <snap-sample>))) "
            "  (define (tc-tick! c) (vector-set! c 0 (+ (vector-ref c 0) 1))) "
            "  (define tc-c (vector 0)) "
            "  (do ((i 0 (+ i 1))) ((= i 40)) (tc-tick! tc-c)) "
            "  (define (tc-disp cb c) (cb c)) "
            "  (define (tc-call cb c x) (tc-disp cb c) (+ x)) "
            "  (do ((i 0 (+ i 1))) ((= i 40)) (tc-call tc-tick! tc-c 0)) "
            "  (define r-tc (tc-call tc-tick! tc-c 1/3)) "
            "  (list r-snap r-tc (vector-ref tc-c 0)))",
            "(6 1/3 81)");

        // 23. JIT abs preserves signed zero -0.0 per GNU Guile 1.8.8
        check_eval("JIT and bytecode abs preserves -0.0 per GNU Guile 1.8.8",
            "(begin "
            "  (define (abs-p x) (abs x)) "
            "  (define (abs-s c x) (vector-set! c 0 x) (abs x)) "
            "  (define ac (vector 0)) "
            "  (do ((i 0 (+ i 1))) ((= i 40)) (abs-p i) (abs-s ac i)) "
            "  (list (negative? (/ 1.0 (abs-p -0.0))) (negative? (/ 1.0 (abs-s ac -0.0))) "
            "        (abs-p -3.5) (abs-s ac -3.5)))",
            "(#t #t 3.5 3.5)");

        // 24. Internal define macro single expansion, macro-binding shadow, and procedure-source letrec
        check_eval("Internal define macro expands once, shadows outer macro, and updates procedure-source",
            "(begin "
            "  (define idm-exp 0) "
            "  (defmacro idm-serial (nm) (set! idm-exp (+ idm-exp 1)) (list 'define nm idm-exp)) "
            "  (define (idm-fn) (idm-serial id) id) "
            "  (defmacro idm-adj (x) 100) "
            "  (defmacro idm-def-loc (nm) (list 'define (list nm 'x) '(+ x 1))) "
            "  (define (idm-run x) (idm-def-loc idm-adj) (idm-adj x)) "
            "  (define (idm-ps x) (define (step y) (+ y 1)) (step x)) "
            "  (idm-ps 1) "
            "  (list (idm-fn) (idm-fn) (idm-fn) (idm-run 4) (idm-run 4) "
            "        (equal? (procedure-source idm-ps) "
            "                '(lambda (x) (letrec ((step (lambda (y) (+ y 1)))) (step x))))))",
            "(1 1 1 5 5 #t)");

        // 25. start-stack / stack-id nested dynamic binding
        check_eval("start-stack dynamically binds stack-id across nested scopes",
            "(begin "
            "  (debug-enable 'debug) "
            "  (let ((r (start-stack 'outer "
            "             (let* ((a (stack-id #t)) "
            "                    (b (start-stack 'inner (stack-id #t))) "
            "                    (c (stack-id #t))) "
            "               (list a b c))))) "
            "    (debug-disable 'debug) r))",
            "(outer inner outer)");

        // 26. Pending signal snapshots active handler + system-async-mark procedure + 4-arg sigaction
        check_eval("Pending signal captures old handler, system-async-mark runs proc on unblock, 4-arg sigaction",
            "(let ((ev '()) (acalls 0)) "
            "  (define (old-h s) (set! ev (cons 'old ev))) "
            "  (define (new-h s) (set! ev (cons 'new ev))) "
            "  (define (tick) (set! acalls (+ acalls 1))) "
            "  (dynamic-wind "
            "    (lambda () (sigaction SIGUSR1 old-h 0 (current-thread))) "
            "    (lambda () "
            "      (let ((during (call-with-blocked-asyncs "
            "                      (lambda () "
            "                        (raise SIGUSR1) "
            "                        (sigaction SIGUSR1 new-h) "
            "                        (system-async-mark tick) "
            "                        acalls)))) "
            "        (raise SIGUSR1) "
            "        (list (reverse ev) during acalls))) "
            "    (lambda () (sigaction SIGUSR1 #f))))",
            "((old new) 0 1)");

        // 27. call/cc re-entering completed call-with-blocked-asyncs extent restores block count
        check_eval("call/cc re-entering completed call-with-blocked-asyncs restores block count",
            "(let ((resume #f) (out '())) "
            "  (call-with-blocked-asyncs "
            "    (lambda () "
            "      (call/cc (lambda (k) (set! resume k))) "
            "      (set! out (cons (catch 'misc-error "
            "                        (lambda () (call-with-unblocked-asyncs (lambda () 'ok))) "
            "                        (lambda (k . a) k)) out)))) "
            "  (if resume (let ((k resume)) (set! resume #f) (k 'again))) "
            "  out)",
            "(ok ok)");

        // 28. Soft-port close hook result/retry + pipe failed seek + socketpair buffered reply + unbuffered write
        check_eval("Ports: soft-port close/retry, failed seek buffer, socketpair reply, unbuffered write close",
            "(begin "
            "  (define sp-ev '()) "
            "  (define sp-att 0) "
            "  (define sp1 (make-soft-port (vector #f #f (lambda () (set! sp-ev (cons 'flush sp-ev))) #f "
            "                (lambda () (set! sp-ev (cons 'close sp-ev)) #f)) \"w\")) "
            "  (define r1 (close-port sp1)) "
            "  (define sp2 (make-soft-port (vector #f #f #f #f "
            "                (lambda () (set! sp-att (+ sp-att 1)) (if (= sp-att 1) (throw 'retry) #t))) \"w\")) "
            "  (define r2 (catch 'retry (lambda () (close-port sp2)) (lambda (k . a) k))) "
            "  (define r2-open (not (port-closed? sp2))) "
            "  (define r2-ok (close-port sp2)) "
            "  (let* ((ep (pipe)) (in (car ep)) (out (cdr ep))) "
            "    (setvbuf in _IOFBF) (display \"ab\" out) (close-port out) "
            "    (let* ((pc1 (read-char in)) "
            "           (sk-err (catch 'system-error (lambda () (seek in 0 SEEK_SET)) (lambda (k . a) k))) "
            "           (pc2 (read-char in))) "
            "      (close-port in) "
            "      (let* ((se (socketpair AF_UNIX SOCK_STREAM 0)) (sa (car se)) (sb (cdr se))) "
            "        (setvbuf sa _IOFBF) (display \"ab\" sb) (force-output sb) (shutdown sb 1) "
            "        (let ((sc1 (read-char sa))) "
            "          (display \"r\" sa) (force-output sa) (shutdown sa 1) "
            "          (let ((sc2 (read-char sb)) (sc3 (read-char sa))) "
            "            (close-port sa) (close-port sb) "
            "            (dynamic-wind "
            "              (lambda () (sigaction SIGPIPE SIG_IGN)) "
            "              (lambda () "
            "                (let* ((up (pipe)) (uout (cdr up))) "
            "                  (setvbuf uout _IONBF) (close-port (car up)) "
            "                  (let* ((ue1 (catch 'system-error (lambda () (write-char #\\x uout)) (lambda (k . a) k))) "
            "                         (ue2 (catch 'system-error (lambda () (close-port uout)) (lambda (k . a) k)))) "
            "                    (list r1 (reverse sp-ev) r2 r2-open r2-ok sp-att pc1 sk-err pc2 sc1 sc2 sc3 ue1 ue2)))) "
            "              (lambda () (sigaction SIGPIPE #f)))))))))",
            "(#f (close) retry #t #t 2 #\\a system-error #\\b #\\a #\\r #\\b system-error #t)");
    }

    // ---- Native C++ Diagnostics: Multi-VM Signal Ownership (Uninitialized, LIFO, FIFO)
    //      & Dead Remembered-Set Lifetime Across Major GC ----
    {
        auto check_native = [](const char* name, bool cond) {
            if (cond) ++g_pass;
            else { ++g_fail; std::cerr << "FAIL [" << name << "]\n"; }
        };

        // 1. Destroying an uninitialized VM while active VM owns SIGUSR1 must NOT clobber SIGUSR1!
        vm().eval_string(
            "(define native-sig-hits 0) "
            "(define (native-sig-handler s) (set! native-sig-hits (+ native-sig-hits 1))) "
            "(sigaction SIGUSR1 native-sig-handler)");
        {
            VM uninit_vm; // intentionally NEVER calls uninit_vm.init(...)!
        }
        SCM sig_ok = vm().eval_string(
            "(let ((still-same (eq? native-sig-handler (car (sigaction SIGUSR1))))) "
            "  (kill (getpid) SIGUSR1) "
            "  (sigaction SIGUSR1 #f) "
            "  (list still-same (= native-sig-hits 1)))");
        check_native("Destroying uninitialized VM preserves active VM's SIGUSR1 handler",
                     vm().write_to_string(sig_ok) == "(#t #t)");

        // 2. Two simultaneously live VMs: LIFO destruction + non-owner sigaction query + ownership transfer
        {
            vm().eval_string(
                "(define vm1-sig-hits 0) "
                "(define (vm1-h s) (set! vm1-sig-hits (+ vm1-sig-hits 1))) "
                "(sigaction SIGUSR1 vm1-h)");
            {
                volatile int a2 = 0;
                VM vm2;
                vm2.init(const_cast<int*>(&a2), false);
                // Querying (sigaction SIGUSR1) from non-owner vm2 must report SIG_DFL, NOT raw trampoline ptr!
                SCM q2 = vm2.eval_string("(= (car (sigaction SIGUSR1)) SIG_DFL)");
                check_native("Non-owner live VM querying (sigaction SIGUSR1) sees SIG_DFL not raw C fn ptr",
                             q2.is_true());
                // vm2 installs its own handler h2 and receives SIGUSR1
                SCM r2 = vm2.eval_string(
                    "(let ((h2-hits 0)) "
                    "  (define (h2 s) (set! h2-hits (+ h2-hits 1))) "
                    "  (sigaction SIGUSR1 h2) "
                    "  (let ((same (eq? h2 (car (sigaction SIGUSR1))))) "
                    "    (kill (getpid) SIGUSR1) "
                    "    (list same h2-hits)))");
                check_native("Second live VM installs & receives its own SIGUSR1 handler",
                             vm2.write_to_string(r2) == "(#t 1)");
            } // vm2 destroyed (LIFO): must transfer SIGUSR1 ownership back to vm1!
            SCM r1 = vm().eval_string(
                "(let ((same (eq? vm1-h (car (sigaction SIGUSR1))))) "
                "  (kill (getpid) SIGUSR1) "
                "  (sigaction SIGUSR1 #f) "
                "  (list same vm1-sig-hits))");
            check_native("After LIFO teardown of vm2, vm1 retains & receives SIGUSR1 handler",
                         vm().write_to_string(r1) == "(#t 1)");
        }

        // 3. Two simultaneously live VMs: FIFO (out-of-order) destruction
        {
            volatile int a_fifo = 0;
            auto vm_a = std::make_unique<VM>();
            vm_a->init(const_cast<int*>(&a_fifo), false);
            vm_a->eval_string(
                "(define (ha s) 'a) "
                "(sigaction SIGUSR1 ha)");
            auto vm_b = std::make_unique<VM>();
            vm_b->init(const_cast<int*>(&a_fifo), false);
            vm_b->eval_string(
                "(define hb-hits 0) "
                "(define (hb s) (set! hb-hits (+ hb-hits 1))) "
                "(sigaction SIGUSR1 hb)");
            // Destroy vm_a FIRST (out-of-order!) while vm_b is still active!
            vm_a.reset();
            SCM rb = vm_b->eval_string(
                "(let ((same (eq? hb (car (sigaction SIGUSR1))))) "
                "  (kill (getpid) SIGUSR1) "
                "  (list same hb-hits))");
            check_native("Out-of-order (FIFO) teardown of vm_a preserves active vm_b's SIGUSR1 handler",
                         vm_b->write_to_string(rb) == "(#t 1)");
            vm_b.reset();
        }
        // Verify original top-level VM is cleanly restored after FIFO teardown
        check_eval("Top-level VM cleanly restored after FIFO multi-VM teardown", "(+ 20 22)", "42");

        // 2. Dead remembered OLD objects (VectorObj on head_ + PairObj in OLD BumpBlock)
        //    must be cleared BEFORE Major GC sweep() so ASan sees ZERO post-sweep UAF!
        {
            auto& h = vm().heap();
            SCM old_vec = vm().make_vector(4, SCM::from_fixnum(0));
            SCM old_pair = vm().cons(SCM::from_fixnum(1), SCM::from_fixnum(2));
            YoungAllocScope ys(h);
            auto mutate_and_drop = [&h](SCM* vp, SCM* pp) __attribute__((noinline)) {
                SCM young_p = vm().cons(SCM::from_fixnum(99), SCM_EOL);
                as_obj<VectorObj>(*vp)->elts[0] = young_p;
                h.write_barrier(as_obj<VectorObj>(*vp), young_p);
                set_car(*pp, young_p);
                *vp = SCM_BOOL_F;
                *pp = SCM_BOOL_F;
            };
            mutate_and_drop(&old_vec, &old_pair);
            // Clobber stack frame residues then force Major GC while YoungAllocScope is STILL active!
            volatile uint64_t scrub[64];
            for (int i = 0; i < 64; ++i) scrub[i] = 0;
            (void)scrub[0];
            h.collect();
            check_native("Major GC safely sweeps dead remembered OLD objects without UAF", true);
        }
    }

    // ---- Test standalone VM heap ownership & repeated clean teardown/re-init ----
    {
        auto check_owned = [](const char* name, bool cond) {
            if (cond) ++g_pass;
            else { ++g_fail; std::cerr << "FAIL [" << name << "]\n"; }
        };
        static int smob_freed_count = 0;
        smob_freed_count = 0;
        for (int iter = 0; iter < 2; ++iter) {
            volatile int inner_anchor = 0;
            VM owned_vm;
            owned_vm.init(const_cast<int*>(&inner_anchor), false);
            // Exercise empty-string cache (per-VM nullstr) across repeated VM lifecycles!
            SCM empty_s = owned_vm.make_string("");
            check_owned("Standalone VM make_string(\"\") returns valid empty string",
                        is_string(empty_s) && as_obj<StringObj>(empty_s)->len == 0);
            SmobTypeInfo info;
            info.name = "test-owned-smob";
            info.free_fn = [](SCM) { ++smob_freed_count; };
            size_t st = owned_vm.make_smob_type(info);
            SCM s = owned_vm.heap().alloc_scm<SmobObj>(st);
            owned_vm.define("held-smob", s);
            SCM r = owned_vm.eval_string(
                "(begin "
                "  (define (owned-churn n) "
                "    (let loop ((i 0) (p '())) "
                "      (if (= i n) (car p) (loop (+ i 1) (cons i '()))))) "
                "  (owned-churn 120000))");
            check_owned("Standalone owned VM evaluates + runs unified JIT GC cleanly",
                        r.is_fixnum() && r.to_fixnum() == 119999);
        }
        check_owned("Standalone owned VM shutdown invokes SMOB free_fn on each cycle", smob_freed_count == 2);
        // Verify previous global VM was restored and still evaluates + JITs cleanly
        check_eval("VM restored after repeated standalone VM teardown", "(+ 100 23)", "123");
    }

    // ---- Batch 3 Regression Coverage (18 fixes: internal begin/macros, stack-id, numbers/GOOPS,
    //      JIT rebound branch, async nesting/coalescing/restore-signals, ports/select/setvbuf/errno) ----
    {
        // 1. Internal begin shadowing, nested begin effects, leading macro memoization, nested macro shadowing
        check_eval("Internal define shadowing begin & nested begin effects",
            "(begin "
            "  (define (ib-run) (define (begin n) (+ n 100)) (begin (begin 1))) "
            "  (define nb-log '()) "
            "  (define (nb-v n) (set! nb-log (cons n nb-log)) n) "
            "  (define (nb-run) (begin (begin (nb-v 1)) (nb-v 2))) "
            "  (let ((a (ib-run)) (b (ib-run)) (c (nb-run)) (d (nb-run))) "
            "    (list a b c d (reverse nb-log))))",
            "(201 201 2 2 (1 2 1 2))");

        check_eval("Leading macro memoization & nested macro binding shadow across bytecode compile",
            "(begin "
            "  (define lm-setting 'first) "
            "  (defmacro lm-read () (list 'quote lm-setting)) "
            "  (define (lm-fn) (lm-read)) "
            "  (define r1 (lm-fn)) "
            "  (set! lm-setting 'second) "
            "  (define r2 (lm-fn)) "
            "  (defmacro nm-adj (x) 100) "
            "  (defmacro nm-def (name) (list 'define (list name 'x) '(+ x 1))) "
            "  (define (nm-make) (lambda (x) (nm-def nm-adj) (nm-adj x))) "
            "  (let ((f1 (nm-make)) (f2 (nm-make))) "
            "    (list r1 r2 (f1 4) (f2 4))))",
            "(first first 5 5)");

        // 2. start-stack / stack-id independent of with-dynamic-state
        check_eval("start-stack / stack-id preserved across with-dynamic-state",
            "(let ((outside (make-dynamic-state))) "
            "  (start-stack 'outer "
            "    (let* ((a (stack-id #t)) "
            "           (b (with-dynamic-state outside (lambda () (stack-id #t)))) "
            "           (c (stack-id #t))) "
            "      (list a b c))))",
            "(outer outer outer)");

        // 3. expt negative zero, imag-part exactness, GOOPS variadic arithmetic
        check_eval("expt -0.0 sign preservation & imag-part exactness",
            "(list (negative? (/ 1.0 (expt -0.0 3))) "
            "      (negative? (expt -0.0 -3)) "
            "      (negative? (/ 1.0 (expt -0.0 2))) "
            "      (exact? (imag-part 2)) "
            "      (exact? (imag-part 2.0)))",
            "(#t #t #f #t #f)");

        check_eval("GOOPS variadic + and * dispatch on intermediate accumulators",
            "(begin "
            "  (use-modules (oop goops)) "
            "  (define-class <vsample> ()) "
            "  (define vs (make <vsample>)) "
            "  (define-method (+ (x <vsample>) (n <integer>)) (+ 100 n)) "
            "  (define-method (+ (n <integer>) (x <vsample>)) x) "
            "  (define-method (* (x <vsample>) (n <integer>)) (* 10 n)) "
            "  (define-method (* (n <integer>) (x <vsample>)) x) "
            "  (list (+ vs 1 2) (+ 0 vs 3) (* vs 2 3) (* 1 vs 3)))",
            "(103 103 60 30)");

        // 4. JIT rebound branch predicate guard (null?, eq?, <)
        check_eval("JIT side-effecting function honors mid-execution rebound null? in branch",
            "(begin "
            "  (define jrb-orig-null? null?) "
            "  (define-class <jrb-sw> ()) "
            "  (define-method (+ (s <jrb-sw>)) "
            "    (set! null? (lambda (x) (or (eq? x 'marker) (jrb-orig-null? x)))) "
            "    0) "
            "  (define (jrb-choose cell x xs) "
            "    (vector-set! cell 0 0) "
            "    (+ x) "
            "    (if (null? xs) 'empty 'present)) "
            "  (dynamic-wind "
            "    (lambda () #f) "
            "    (lambda () "
            "      (let ((cell (vector 0))) "
            "        (do ((i 0 (+ i 1))) ((= i 40)) (jrb-choose cell 0 'marker)) "
            "        (list (jrb-choose cell (make <jrb-sw>) 'marker) (null? 'marker)))) "
            "    (lambda () (set! null? jrb-orig-null?))))",
            "(empty #t)");

        // 5. Nested async catch, blocked signal coalescing, restore-signals preserving pending thunk
        check_eval("Async nested catch, blocked signal coalescing, restore-signals preserves asyncs",
            "(begin "
            "  (define anc-res 'pending) "
            "  (define (anc-inner) (throw 'anc-nested)) "
            "  (define (anc-outer) "
            "    (set! anc-res (catch 'anc-nested "
            "                    (lambda () (system-async-mark anc-inner) (select '() '() '() 0) 'ret) "
            "                    (lambda args 'caught-inside)))) "
            "  (define r-nest (catch 'anc-nested "
            "                   (lambda () (system-async-mark anc-outer) (select '() '() '() 0) anc-res) "
            "                   (lambda args 'escaped))) "
            "  (define bsc-n 0) "
            "  (define (bsc-h s) (set! bsc-n (+ bsc-n 1))) "
            "  (define r-coal "
            "    (dynamic-wind "
            "      (lambda () (sigaction SIGUSR1 bsc-h)) "
            "      (lambda () "
            "        (call-with-blocked-asyncs (lambda () (raise SIGUSR1) (raise SIGUSR1))) "
            "        (let ((a bsc-n)) (raise SIGUSR1) (list a bsc-n))) "
            "      (lambda () (sigaction SIGUSR1 #f)))) "
            "  (define r-rst "
            "    (let ((calls 0)) "
            "      (call-with-blocked-asyncs "
            "        (lambda () "
            "          (system-async-mark (lambda () (set! calls (+ calls 1)))) "
            "          (restore-signals))) "
            "      calls)) "
            "  (list r-nest r-coal r-rst))",
            "(caught-inside (1 2) 1)");

        // 6. Ports & POSIX: collected file output flush, fractional select timeout, setvbuf, EADDRINUSE, string-port failed seek
        check_eval("Ports & POSIX: GC file flush, fractional select, setvbuf, EADDRINUSE, string-port seek",
            "(begin "
            "  (let* ((p (pipe)) (in (car p)) (out (cdr p))) "
            "    (setvbuf out _IOFBF) "
            "    (display \"ab\" out) "
            "    (let ((err (catch 'out-of-range (lambda () (setvbuf out _IOFBF -1) 'ok) (lambda (k . a) k))) "
            "          (flushed? (pair? (car (select (list in) '() '() 0))))) "
            "      (close-port out) (close-port in) "
            "      (let* ((p2 (pipe)) (in2 (car p2)) (out2 (cdr p2))) "
            "        (setvbuf in2 _IOFBF 2) "
            "        (display \"abcd\" out2) "
            "        (close-port out2) "
            "        (let* ((sel-ok (equal? (select (list in2) '() '() 0.125) (list (list in2) '() '()))) "
            "               (c1 (read-char in2)) "
            "               (d1 (drain-input in2)) "
            "               (c2 (read-char in2))) "
            "          (close-port in2) "
            "          (let* ((sp (open-input-string \"ab\")) "
            "                 (pk (peek-char sp)) "
            "                 (sk (catch #t (lambda () (seek sp -1 SEEK_SET)) (lambda (k . a) k))) "
            "                 (rc (read-char sp))) "
            "            (close-port sp) "
            "            (list err flushed? sel-ok c1 d1 c2 pk sk rc (integer? EADDRINUSE))))))))",
            "(out-of-range #f #t #\\a \"b\" #\\c #\\a misc-error #\\a #t)");

        // ---- Crash/UAF/Cycle Safety Diagnostics from Code Audit ----
        check_eval("Audit: module-import-interface cycle, env-fold GC, import-env validation, hashx rehash safety",
            "(let* ((m1 (make-module 7)) (m2 (make-module 7))) "
            "  (set-module-uses! m1 (list m2)) "
            "  (set-module-uses! m2 (list m1)) "
            "  (let* ((r-mod-cyc (module-import-interface m1 'nonexistent)) "
            "         (leaf (make-leaf-environment)) "
            "         (_ (begin "
            "              (environment-define leaf 'k1 (string-append \"val-\" \"one\")) "
            "              (environment-define leaf 'k2 (string-append \"val-\" \"two\")))) "
            "         (r-env-fold (environment-fold leaf "
            "                       (lambda (k v acc) "
            "                         (environment-undefine leaf 'k1) "
            "                         (environment-undefine leaf 'k2) "
            "                         (gc) "
            "                         (cons (cons k v) acc)) '())) "
            "         (imp (make-import-environment '() #f)) "
            "         (r-imp-err (catch #t (lambda () (import-environment-set-imports! imp (list 42))) (lambda (k . a) k))) "
            "         (ht (make-hash-table 3)) "
            "         (boom #f) "
            "         (hfn (lambda (k sz) (if (and boom (> sz 31)) (throw 'rehash-boom) (modulo (hash k sz) sz)))) "
            "         (_ (do ((i 0 (+ i 1))) ((= i 27)) (hashx-set! hfn assoc ht i (* i 10)))) "
            "         (_ (set! boom #t)) "
            "         (r-rehash-err (catch 'rehash-boom (lambda () (hashx-set! hfn assoc ht 27 270)) (lambda (k . a) k))) "
            "         (r-rehash-ok (begin (set! boom #f) "
            "                             (list (hashx-ref hfn assoc ht 0) "
            "                                   (hashx-ref hfn assoc ht 15) "
            "                                   (hashx-ref hfn assoc ht 27))))) "
            "    (list r-mod-cyc (length r-env-fold) r-imp-err r-rehash-err r-rehash-ok)))",
            "(#f 2 wrong-type-arg rehash-boom (0 150 270))");

        check_eval("Audit: cyclic equal? (lists, structs, arrays), cyclic list ops, GOOPS %method-more-specific? dotted rest",
            "(begin "
            "  (use-modules (oop goops)) "
            "  (let* ((l1 (list 1)) (l2 (list 1))) "
            "    (set-cdr! l1 l1) (set-cdr! l2 l2) "
            "    (let* ((eq-list (equal? l1 l2)) "
            "           (memq-cyc (catch #t (lambda () (memq 'x l1)) (lambda (k . a) k))) "
            "           (copy-cyc (catch #t (lambda () (list-copy l1)) (lambda (k . a) k))) "
            "           (vt (make-vtable-vtable \"pw\" 0)) "
            "           (svt (make-struct vt 0 (make-struct-layout \"pw\"))) "
            "           (s1 (make-struct svt 0 #f)) (s2 (make-struct svt 0 #f))) "
            "      (struct-set! s1 0 s1) (struct-set! s2 0 s2) "
            "      (let* ((eq-struct (equal? s1 s2)) "
            "             (a1 (make-array #f 1 1)) (a2 (make-array #f 1 1))) "
            "        (array-set! a1 a1 0 0) (array-set! a2 a2 0 0) "
            "        (let* ((eq-arr (equal? a1 a2)) "
            "               (ms (module-ref (resolve-module '(oop goops)) '%method-more-specific?)) "
            "               (m1 (make <method> #:specializers (cons <integer> <top>) #:procedure (lambda (x . r) 1))) "
            "               (m2 (make <method> #:specializers (cons <number> <top>) #:procedure (lambda (x . r) 2))) "
            "               (ms-err (catch #t (lambda () (ms m1 m2 '())) (lambda (k . a) k))) "
            "               (ms-ok (ms m1 m2 (list <integer>)))) "
            "          (list eq-list memq-cyc copy-cyc eq-struct eq-arr ms-err ms-ok))))))",
            "(#t wrong-type-arg wrong-type-arg #t #t wrong-type-arg #t)");
    }

    std::cout << "C++ Tests: " << g_pass << " passed, " << g_fail << " failed.\n";
    return g_fail == 0 ? 0 : 1;
}
