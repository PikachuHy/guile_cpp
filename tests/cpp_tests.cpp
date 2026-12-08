#include "guile_cpp/vm.hpp"
#include "guile_cpp/runtime_views.hpp"
#include "guile_cpp/bytecode_ops.hpp"
#if defined(__aarch64__) && defined(__APPLE__)
#include "../src/jit/jit_internal.hpp"
#include "../src/jit/jit_ir.hpp"
#endif
#include <iostream>
#include <type_traits>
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
    auto& v = vm();

    // First test core VM without boot-9 (use real hardware frame address so ASan fake stack cannot skew bounds)
    v.init(__builtin_frame_address(0), false);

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
            "  (let ((res (alloc-loop 450000))) "
            "    (let* ((s1 (gc-stats)) "
            "           (gc1 (cdr (assq 'gc-times s1))) "
            "           (tot1 (cdr (assq 'total-cells-allocated s1))) "
            "           (live (gc-live-object-stats))) "
            "      (and (> gc1 gc0) "
            "           (> (- tot1 tot0) 100000) "
            "           (= (car res) 449999) "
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
            SCM old_pair = vm().cons(imm_fixnum(1), imm_fixnum(2));
            YoungAllocScope ys(h);
            auto mutate_and_drop = [&h](SCM* vp, SCM* pp) __attribute__((noinline)) {
                HandleScope hs(h);
                Handle h_pp = hs.create(*pp);
                Handle h_yp = hs.create(vm().cons(imm_fixnum(99), SCM_EOL_R));
                auto* vo = as_obj<VectorObj>(*vp);
                vo->elts.set(h, vo, 0, h_yp.get());
                set_car(h_pp, h_yp);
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

        // Architecture tests: ScmRootVec non-LIFO intrusive list, HandleScope, and noexcept GC / throwing smob finalizer
        {
            auto check_arch = [](const char* name, bool cond) {
                if (cond) { ++g_pass; }
                else { ++g_fail; std::cerr << "FAIL: " << name << "\n"; }
            };
            auto& v = vm();
            auto& h = v.heap();

            // 1. Out-of-order ScmRootVec destruction must not corrupt remaining root spans
            auto v1 = std::make_unique<ScmRootVec>(h);
            auto v2 = std::make_unique<ScmRootVec>(h);
            v1->push_back(v.make_string("root-v1-alive"));
            v2->push_back(v.make_string("root-v2-alive"));
            v1.reset(); // Destroy older span FIRST (non-LIFO!)
            h.collect();
            for (int i = 0; i < 200; ++i) (void)v.make_string("churn-padding");
            h.collect();
            bool v2_ok = false;
            {
                NoGcScope no_gc(h);
                v2_ok = is_string((*v2)[0]) && as_obj<StringObj>((*v2)[0])->view(no_gc) == "root-v2-alive";
            }
            v2.reset();
            check_arch("Arch: ScmRootVec non-LIFO unlink preserves active spans across GC", v2_ok);

            // 2. HandleScope roots SCM values across GC and restores watermark on exit
            size_t mark0 = h.handle_stack_size();
            bool hs_ok = false;
            {
                HandleScope hs(h);
                Handle hs1 = hs.create(v.make_string("handle-alive"));
                h.collect();
                for (int i = 0; i < 200; ++i) (void)v.make_string("handle-churn");
                h.collect();
                {
                    NoGcScope no_gc(h);
                    hs_ok = is_string(hs1.get()) && as_obj<StringObj>(hs1.get())->view(no_gc) == "handle-alive";
                }
            }
            check_arch("Arch: HandleScope roots across GC and restores watermark", hs_ok && h.handle_stack_size() == mark0);

            // 3. Smob finalizer throwing an exception runs outside GC and never wedges in_gc_
            static int fin_called = 0;
            SmobTypeInfo sinfo;
            sinfo.name = "test-throw-smob";
            sinfo.free_fn = [](SCM) {
                ++fin_called;
                throw std::runtime_error("smob finalizer error");
            };
            size_t smob_t = v.make_smob_type(sinfo);
            struct SmobAllocHelper {
                [[gnu::noinline]] static void alloc_one(Heap& heap, size_t t) {
                    (void)heap.alloc_scm<SmobObj>(t);
                }
                [[gnu::noinline]] static uintptr_t scrub_stack() {
                    volatile uintptr_t buf[512];
                    for (int i = 0; i < 512; ++i) buf[i] = 0;
                    return buf[0];
                }
            };
            for (int i = 0; i < 4; ++i) SmobAllocHelper::alloc_one(h, smob_t);
            (void)SmobAllocHelper::scrub_stack();
            // Run GC twice (two-phase finalization + subsequent reclamation)
            size_t gc_before = h.gc_times();
            h.collect();
            h.collect();
            size_t gc_after = h.gc_times();
            check_arch("Arch: throwing smob finalizer does not wedge in_gc_ or abort GC",
                       gc_after >= gc_before + 2 && fin_called >= 1);

            // 4. Phase 1 GC safety primitives: GcSlot, VarFlag, PinnedStringView, DisallowGC
            {
                // VarFlag typed helpers
                SCM v_scm = h.alloc_scm<VariableObj>(SCM::from_fixnum(1));
                auto* vo = as_obj<VariableObj>(v_scm);
                bool vf_ok = !has_var_flag(vo, VarFlag::JitGuard);
                set_var_flag(vo, VarFlag::JitGuard);
                vf_ok = vf_ok && has_var_flag(vo, VarFlag::JitGuard) && !has_var_flag(vo, VarFlag::FastArith);
                clear_var_flag(vo, VarFlag::JitGuard);
                vf_ok = vf_ok && !has_var_flag(vo, VarFlag::JitGuard);
                check_arch("Arch: VarFlag typed helpers set/test/clear cleanly", vf_ok);

                // GcSlot write-barrier enforcement on BoxObj
                SCM b_scm = h.alloc_scm<BoxObj>(SCM::from_fixnum(10));
                auto* bx = as_obj<BoxObj>(b_scm);
                bx->val.set(h, bx, SCM::from_fixnum(42));
                check_arch("Arch: GcSlot::set updates slot and preserves value",
                           bx->val.get() == SCM::from_fixnum(42));

                // PinnedStringView pins StringBuf against aggressive compaction
                SCM s_scm = v.make_string(std::string(512, 'a') + "hello-pinned");
                PinnedStringView psv(s_scm);
                SCM sub_scm = h.alloc_scm<StringObj>(psv.buf_handle(), 512, 12, false);
                s_scm = SCM_BOOL_F; // drop original full string; only slice remains
                bool pin_ok = false;
                {
                    PinnedStringView psv(sub_scm);
                    const char* ptr_before = psv.data();
                    h.compact_strings(true); // must NOT reallocate while PinnedStringView holds shared_ptr!
                    pin_ok = (psv.data() == ptr_before) && (psv.view() == "hello-pinned");
                }
                check_arch("Arch: PinnedStringView prevents StringBuf relocation during aggressive compaction", pin_ok);

                // DisallowGC nesting depth
                uint32_t d0 = h.no_gc_depth();
                bool d_ok = (d0 == 0);
                {
                    DisallowGC ng1(h);
                    d_ok = d_ok && (h.no_gc_depth() == 1);
                    {
                        DisallowGC ng2(h);
                        d_ok = d_ok && (h.no_gc_depth() == 2);
                    }
                    d_ok = d_ok && (h.no_gc_depth() == 1);
                }
                d_ok = d_ok && (h.no_gc_depth() == 0);
                check_arch("Arch: DisallowGC RAII nesting depth", d_ok);
            }

            // 5. Phase 3 Standalone EscapeAnalysis unit tests
            {
                auto eval_cl = v.eval_string("(module-eval-closure (current-module))");
                auto analyze = [&](const char* fn_name, const char* formals_s, const char* body_s) {
                    SCM fn_sym = fn_name ? v.make_symbol(fn_name) : SCM_BOOL_F;
                    SCM formals = v.read_from_string(formals_s);
                    SCM body = v.read_from_string(body_s);
                    return bytecode_analyze_escape(fn_sym, formals, body, eval_cl);
                };
                auto has_sym = [&](const std::vector<SCM>& vec, const char* nm) {
                    SCM s = v.make_symbol(nm);
                    for (SCM x : vec) if (x == s) return true;
                    return false;
                };

                // (a) cpstak-style call-only continuation: k is bit 3, has_escaping_lambda == false!
                auto r_cps = analyze("takl", "(x y z k)",
                    "((if (not (< y x)) (k z) (takl (- x 1) y z (lambda (v1) (takl (- y 1) z x (lambda (v2) (k v2)))))))");
                check_arch("EscapeAnalysis: cpstak call-only continuation keeps has_escaping_lambda=false",
                           r_cps.call_only_arg_mask == (1u << 3) && !r_cps.has_escaping_lambda);

                // (b) Unused parameter (letrec-closure-environment-sharing): must NOT be marked call-only!
                auto r_unused = analyze("f", "(x k)", "((+ x 1))");
                check_arch("EscapeAnalysis: unused parameter is NOT call-only (saw_call=false)",
                           r_unused.call_only_arg_mask == 0);

                // (c) Escaping continuation parameter (returned in a pair): NOT call-only!
                auto r_esc_param = analyze("f", "(x k)", "((cons k (k x)))");
                check_arch("EscapeAnalysis: escaping parameter is NOT call-only",
                           r_esc_param.call_only_arg_mask == 0);

                // (d) Mixed call-only param + genuinely escaping lambda passed to k: has_escaping_lambda == true!
                auto r_mixed = analyze("f", "(x k)",
                    "((k (lambda () x)))");
                check_arch("EscapeAnalysis: mixed escaping lambda sets has_escaping_lambda=true",
                           r_mixed.call_only_arg_mask == (1u << 1) && r_mixed.has_escaping_lambda &&
                           has_sym(r_mixed.captured_syms, "x"));

                // (e) Shadowed quote does not hide inner set! mutation!
                auto r_shadow = analyze(nullptr, "(x)",
                    "((let ((quote (lambda (v) v))) (quote (set! x 99)) x))");
                check_arch("EscapeAnalysis: shadowed quote preserves set! mutation tracking",
                           has_sym(r_shadow.mutated_syms, "x"));
            }

            // 6. Refactoring 2 & 4 structural invariants: GcSlot, JIT ABI layout, exhaustive OpTraits
            {
                static_assert(!std::is_copy_assignable_v<GcSlot>);
                static_assert(!std::is_assignable_v<GcSlot&, SCM>);
                static_assert(sizeof(GcSlot) == sizeof(SCM) && alignof(GcSlot) == alignof(SCM));
                static_assert(std::is_same_v<decltype(PairObj::car), GcSlot>);
                static_assert(std::is_same_v<decltype(PairObj::cdr), GcSlot>);
                static_assert(std::is_same_v<decltype(ClosureObj::bytecode), GcSlot>);
                static_assert(std::is_same_v<decltype(StructObj::vtable), GcSlot>);

                PairObj p_probe(SCM_BOOL_T, SCM_BOOL_F);
                auto p_base = reinterpret_cast<uintptr_t>(&p_probe);
                check_arch("JIT ABI: PairObj car@+16, cdr@+24, sizeof==32",
                           sizeof(PairObj) == 32 &&
                           (reinterpret_cast<uintptr_t>(&p_probe.car) - p_base) == 16 &&
                           (reinterpret_cast<uintptr_t>(&p_probe.cdr) - p_base) == 24);

                ClosureObj cl_probe(SCM_EOL, SCM_EOL, SCM_EOL);
                auto cl_base = reinterpret_cast<uintptr_t>(&cl_probe);
                check_arch("JIT ABI: ClosureObj bytecode@+16, inline_upvals@+24",
                           (reinterpret_cast<uintptr_t>(&cl_probe.bytecode) - cl_base) == 16 &&
                           (reinterpret_cast<uintptr_t>(cl_probe.inline_upvals_ptr()) - cl_base) == 24);

                check_arch("OpMeta (bytecode_ops.def): fixed-width ISA, guards & side-effect flags exact",
                           OP_NUM_OPS == 100 &&
                           op_guard_kind(OP_ADD2) == GuardKind::Arith &&
                           op_guard_kind(OP_CAR) == GuardKind::Core &&
                           op_guard_kind(OP_PRIM_EQ) == GuardKind::Core &&
                           op_guard_kind(OP_PRIM_CONS) == GuardKind::None &&
                           op_is_branch(OP_JUMP) && op_is_branch(OP_JUMP_IF_FALSE) &&
                           !op_is_branch(OP_ADD2) &&
                           op_jit_eligible(OP_VEC_SET) && op_has_side_effect(OP_VEC_SET) &&
                           op_jit_eligible(OP_GLOBAL_SET) && op_has_side_effect(OP_GLOBAL_SET) &&
                           !op_jit_eligible(OP_DEFINE_GLOBAL) && op_has_side_effect(OP_DEFINE_GLOBAL) &&
                           op_has_side_effect(OP_NUM_OPS));
            }

            // 7. ScmRootSpan roots HEAP-allocated SCM arrays across Major GC (not on C stack!)
            {
                static_assert(std::is_constructible_v<RootedScm, const Handle&>,
                              "RootedScm must accept Handle");
                static_assert(std::is_constructible_v<RootedScm, ImmScm>,
                              "RootedScm must accept ImmScm");
                static_assert(!std::is_constructible_v<RootedScm, SCM>,
                              "RootedScm must forbid bare SCM at compile time");
                {
                    NoGcScope no_gc(v.heap());
                    check_arch("NoGcScope increments Heap::no_gc_depth()", v.heap().no_gc_depth() == 1);
                }
                check_arch("NoGcScope restores Heap::no_gc_depth() on exit", v.heap().no_gc_depth() == 0);
                auto arr = std::make_unique<SCM[]>(3);
                arr[0] = v.cons(imm_fixnum(11), imm_fixnum(22));
                arr[1] = v.make_string("rooted-span-str");
                arr[2] = v.make_vector(2, SCM::from_fixnum(33));
                ScmRootSpan span(v.heap(), arr.get(), 3);
                (void)SmobAllocHelper::scrub_stack();
                v.heap().collect();
                check_arch("ScmRootSpan preserves heap-allocated SCM array across Major GC",
                           is_pair(arr[0]) && car(arr[0]).to_fixnum() == 11 &&
                           is_string(arr[1]) && as_obj<StringObj>(arr[1])->to_std_string() == "rooted-span-str" &&
                           is_vector(arr[2]) && as_obj<VectorObj>(arr[2])->elts[0].to_fixnum() == 33);
            }

            // 8. run_pending_finalizers keeps remaining queued SMOBs alive without tracing dead children
            {
                static int g_fin_gc_runs = 0;
                static int g_mark_after_fin_bad = 0;
                g_fin_gc_runs = 0;
                g_mark_after_fin_bad = 0;
                SmobTypeInfo ti;
                ti.name = "gc-triggering-smob";
                ti.mark = [](SCM s, std::function<void(SCM)>&) {
                    auto* sm = as_obj<SmobObj>(s);
                    if (sm->fin_queued || sm->finalized) ++g_mark_after_fin_bad;
                };
                ti.free_fn = [](SCM) {
                    ++g_fin_gc_runs;
                    vm().heap().collect();
                };
                size_t stype = v.make_smob_type(ti);
                SmobAllocHelper::alloc_one(v.heap(), stype);
                SmobAllocHelper::alloc_one(v.heap(), stype);
                (void)SmobAllocHelper::scrub_stack();
                v.heap().collect();
                v.heap().collect();
                check_arch("run_pending_finalizers finalizes queued SMOBs safely without re-tracing dead children",
                           g_fin_gc_runs >= 1 && g_mark_after_fin_bad == 0);
            }

            // 9. Per-VM GOOPS port-class isolation AND Heap::shutdown() never double-finalizes SMOBs
            {
                static int g_shutdown_fin_count = 0;
                g_shutdown_fin_count = 0;
                bool v2_iso = false;
                {
                    VM v2;
                    v2.init(__builtin_frame_address(0), false);
                    v2_iso = (v2.goops_port_classes.size() == 4 && v2.goops_hell.empty()) &&
                             v2.eval_string("((lambda (x) (+ x 1)) 41)").to_fixnum() == 42;
                    SmobTypeInfo ti;
                    ti.name = "shutdown-once-smob";
                    ti.free_fn = [](SCM) {
                        ++g_shutdown_fin_count;
                    };
                    size_t stype = v2.make_smob_type(ti);
                    SmobAllocHelper::alloc_one(v2.heap(), stype);
                    (void)SmobAllocHelper::scrub_stack();
                    v2.heap().collect(); // finalizes SMOB (marks finalized=true, leaves shell on head_ until next GC)
                    // v2 destructor calls bytecode_reset_engine() & Heap::shutdown(&v2)!
                }
                v.heap().collect(); // must not see dangling active_bc/saved_active_bcs from destroyed v2!
                check_arch("Heap::shutdown does not double-finalize SMOBs and keeps per-VM GOOPS port classes isolated",
                           v2_iso && g_shutdown_fin_count == 1);
            }

            // 10. Heap::shutdown() finalizes queued-but-unrun SMOBs exactly once before destroying head_
            {
                static int g_queued_fin_count = 0;
                static bool g_queued_child_alive = false;
                g_queued_fin_count = 0;
                g_queued_child_alive = false;
                {
                    VM v3;
                    v3.init(__builtin_frame_address(0), false);
                    SmobTypeInfo ti;
                    ti.name = "shutdown-queued-smob";
                    ti.free_fn = [](SCM s) {
                        ++g_queued_fin_count;
                        // Accessing the SMOB's own fields during shutdown Pass 1 must still be valid!
                        if (as_obj<SmobObj>(s)->tag == ObjTag::Smob) {
                            g_queued_child_alive = true;
                        }
                    };
                    size_t stype = v3.make_smob_type(ti);
                    // Allocate live SMOB (never collected prior to shutdown) — shutdown must finalize it once
                    HandleScope hs(v3.heap());
                    Handle h_live = hs.create(v3.heap().alloc_scm<SmobObj>(stype));
                    (void)h_live;
                }
                check_arch("Heap::shutdown finalizes unfinalized SMOBs safely in Pass 1 before deleting head_",
                           g_queued_fin_count == 1 && g_queued_child_alive);
            }

            // 11. 64-bit Lehmer GCD worst-case Fibonacci & adversarial inputs (zero signed i128 overflow UB under UBSan)
            {
                BigInt f0(int64_t{1}), f1(int64_t{1});
                for (int i = 0; i < 600; ++i) {
                    BigInt nxt = BigInt::add(f0, f1);
                    f0 = std::move(f1);
                    f1 = std::move(nxt);
                }
                BigInt g_fib = BigInt::gcd(f1, f0);
                // Also test large multi-limb GCD with common factor
                BigInt factor = BigInt::add(BigInt::mul_2exp(BigInt(int64_t{1}), 190), BigInt(int64_t{123456789}));
                BigInt p1 = BigInt::mul(f1, factor);
                BigInt p2 = BigInt::mul(f0, factor);
                BigInt g_scaled = BigInt::gcd(p1, p2);
                check_arch("BigInt::gcd 64-bit Lehmer worst-case Fibonacci & scaled inputs (UBSan clean)",
                           BigInt::cmp(g_fib, BigInt(int64_t{1})) == 0 && BigInt::cmp(g_scaled, factor) == 0);
            }

            // 12. SchemeThrow & std::exception_ptr payloads are automatically GC-rooted across Minor & Major GC (#2)
            {
                std::exception_ptr eptr;
                {
                    YoungAllocScope ys(h);
                    HandleScope hs(h);
                    Handle h_tag = hs.create(v.make_symbol("exc-gc-root"));
                    Handle h_p = hs.create(v.cons(RootedScm::from_rooted(SCM::from_fixnum(777)),
                                                  RootedScm::from_rooted(SCM::from_fixnum(888))));
                    Handle h_args = hs.create(v.list1(h_p));
                    try {
                        throw SchemeThrow(h_tag.get(), h_args.get());
                    } catch (...) {
                        eptr = std::current_exception();
                    }
                }
                // Force both young allocation pressure & full major GC while payload lives ONLY inside std::exception_ptr!
                for (int i = 0; i < 500; ++i) {
                    (void)v.cons(RootedScm::from_rooted(SCM::from_fixnum(i)), SCM_EOL_R);
                }
                h.collect();
                h.collect();
                bool survived = false;
                try {
                    std::rethrow_exception(eptr);
                } catch (const SchemeThrow& ex) {
                    survived = is_symbol(ex.key) && is_pair(ex.args) && is_pair(car(ex.args)) &&
                               car(car(ex.args)) == SCM::from_fixnum(777) &&
                               cdr(car(ex.args)) == SCM::from_fixnum(888);
                }
                check_arch("SchemeThrow payload inside std::exception_ptr survives Minor & Major GC", survived);
            }

            // 13. ScmRootVec private-encapsulated reserve/assign/alloc_vector under GC (#3)
            {
                ScmRootVec rv(h);
                rv.reserve(64);
                for (int i = 0; i < 64; ++i) {
                    rv.push_back(v.cons(RootedScm::from_rooted(SCM::from_fixnum(i)), SCM_EOL_R));
                }
                h.collect();
                SCM vec_scm = h.alloc_vector(rv);
                bool ok = rv.empty() && is_vector(vec_scm) && as_obj<VectorObj>(vec_scm)->elts.size() == 64 &&
                          is_pair(as_obj<VectorObj>(vec_scm)->elts[63]) &&
                          car(as_obj<VectorObj>(vec_scm)->elts[63]) == SCM::from_fixnum(63);
                check_arch("ScmRootVec safe API + Heap::alloc_vector preserves roots across GC", ok);
            }

            // 14. BigInt LimbAlloc exception safety & zero-length to_be_bytes (Round 16)
            {
                BigInt bi(int64_t{123456789});
                bool threw_alloc = false;
                try {
                    (void)bi.alloc_uninit(BigInt::MAX_LIMBS + 1);
                } catch (const std::overflow_error&) {
                    threw_alloc = true;
                }
                bool threw_reserve = false;
                try {
                    bi.reserve(BigInt::MAX_LIMBS + 1);
                } catch (const std::overflow_error&) {
                    threw_reserve = true;
                }
                // bi must still be intact, inline, and destroy cleanly without corrupting LimbPool!
                bool intact = threw_alloc && threw_reserve &&
                              bi.capacity() == BigInt::INLINE_CAP &&
                              BigInt::cmp(bi, BigInt(int64_t{123456789})) == 0;
                // Zero-length to_be_bytes with nullptr must not invoke memset(nullptr, 0, 0) UB!
                BigInt zero(int64_t{0});
                bool zero_be_ok = BigInt::to_be_bytes(zero.view(), nullptr, 0);
                check_arch("BigInt LimbAlloc exception safety & zero-length to_be_bytes(nullptr, 0)",
                           intact && zero_be_ok);
            }

            // 15. BigInt::fdiv_qr aliased outputs + BigInt(BigIntView) normalization (H11)
            {
                BigInt a = BigInt::neg(BigInt::add_ui(BigInt::ui_pow_ui(10, 60), 12345));
                BigInt b = BigInt::add_ui(BigInt::ui_pow_ui(10, 48), 6789);
                BigInt q_ref, r_ref;
                BigInt::fdiv_qr(a.view(), b.view(), q_ref, r_ref);
                // Alias r with b (must not UAF when tdiv_qr frees b's heap limbs!)
                BigInt q_alias, r_alias = b;
                BigInt::fdiv_qr(a.view(), r_alias.view(), q_alias, r_alias);
                bool alias_ok = (BigInt::cmp(q_ref, q_alias) == 0) && (BigInt::cmp(r_ref, r_alias) == 0);
                // Unnormalized BigIntView with trailing zero limbs must normalize on construction
                uint64_t raw_limbs[4] = {42ULL, 0ULL, 0ULL, 0ULL};
                BigIntView unnorm{raw_limbs, 4, false};
                BigInt norm_bi(unnorm);
                uint64_t zero_limbs[2] = {0ULL, 0ULL};
                BigInt neg_zero_bi(BigIntView{zero_limbs, 2, true});
                bool norm_ok = (norm_bi.size() == 1) && norm_bi.fits_i64() && (norm_bi.to_i64() == 42) &&
                               neg_zero_bi.is_zero() && (neg_zero_bi.sgn() == 0);
                check_arch("BigInt::fdiv_qr aliased output safety & BigInt(BigIntView) normalization (H11)",
                           alias_ok && norm_ok);
            }

            // 16. P0 Regression: ARM64 JIT OP_VECTORP must return #t for WeakVector
            {
                SCM r = v.eval_string(
                    "(let ((wv (make-weak-vector 3)) "
                    "      (chk (lambda (x) (vector? x)))) "
                    "  (let loop ((i 0) (acc #t)) "
                    "    (if (< i 500) (loop (+ i 1) (and acc (chk wv))) acc)))");
                check_arch("JIT OP_VECTORP returns #t for WeakVector", r == SCM_BOOL_T);
            }

            // 17. P0 Regression: Cyclic formals inside letrec lambda must error, not hang
            {
                SCM r = v.eval_string(
                    "(catch #t "
                    "  (lambda () "
                    "    (let ((fm (list 'a 'b))) "
                    "      (set-cdr! (cdr fm) fm) "
                    "      (primitive-eval `(letrec ((f (lambda ,fm 1))) f)) "
                    "      #f)) "
                    "  (lambda (key . args) #t))");
                check_arch("letrec cyclic lambda formals throws error instead of hanging", r == SCM_BOOL_T);
            }

            // 18. P0 Regression: truncated-print respects char_budget on huge vectors
            {
                SCM r = v.eval_string(
                    "(let ((s (call-with-output-string "
                    "           (lambda (p) (truncated-print (make-vector 100000 1) #:port p #:width 20))))) "
                    "  (<= (string-length s) 24))");
                check_arch("truncated-print respects char_budget on huge vectors", r == SCM_BOOL_T);
            }

            // 19. P0 Regression: Guardian resurrecting a FluidObj preserves its dynamic-state value
            //     and never recycles its fluid ID to a subsequent (make-fluid).
            //     Allocate a small batch of fluids so an unrelated recycled malloc address in
            //     main()'s large conservative C stack frame cannot pin the lone test fluid.
            {
                SCM r = v.eval_string(
                    "(let ((g (make-guardian))) "
                    "  (let lp ((i 0)) "
                    "    (if (< i 16) "
                    "        (begin "
                    "          (let ((f (make-fluid))) "
                    "            (fluid-set! f 'alive-val) "
                    "            (g f)) "
                    "          (lp (+ i 1))))) "
                    "  (let scrub ((n 32)) "
                    "    (if (> n 0) (begin (equal? (list 1 2 3 4) (list 1 2 3 4)) (scrub (- n 1))) 0)) "
                    "  (gc) (gc) "
                    "  (let* ((resurrected (g)) "
                    "         (fresh (make-fluid))) "
                    "    (fluid-set! fresh 'fresh-val) "
                    "    (and (fluid? resurrected) "
                    "         (eq? (fluid-ref resurrected) 'alive-val) "
                    "         (eq? (fluid-ref fresh) 'fresh-val))))");
                check_arch("Guardian-resurrected FluidObj preserves dynamic-state slot after GC", r == SCM_BOOL_T);
            }

            // 20. H2 Regression: dead pure push with FP arithmetic must pass verify_ir
            {
                SCM r = v.eval_string(
                    "(begin "
                    "  (define (h2-fn x) "
                    "    (let loop ((i 0) (acc 0.0)) "
                    "      (if (< i 500) "
                    "          (loop (+ i 1) (+ acc (+ (+ x 2.5) (begin #t 3.5)))) "
                    "          acc))) "
                    "  (list (h2-fn 1.5) h2-fn))");
                bool val_ok = is_pair(r) && car(r).is_heap() && as_obj<Obj>(car(r))->tag == ObjTag::Real &&
                              std::fabs(as_obj<RealObj>(car(r))->val - 3750.0) < 1e-9;
                bool ir_ok = true;
#if defined(__aarch64__) && defined(__APPLE__)
                SCM fn_scm = car(cdr(r));
                if (is_closure(fn_scm) && is_bytecode(as_obj<ClosureObj>(fn_scm)->bytecode)) {
                    ClosureObj* cl = as_obj<ClosureObj>(fn_scm);
                    BytecodeObj* bc = as_obj<BytecodeObj>(cl->bytecode);
                    std::unordered_map<BytecodeObj*, int> cmap;
                    cmap[bc] = 0;
                    jit::PrepassInfo info;
                    ir_ok = jit::run_prepass(cl, bc, 0, cmap, {}, info);
                    if (ir_ok) {
                        jit::IrFunc ir;
                        ir_ok = jit::build_ir(bc, info, bc->max_locals, bc->max_locals, ir);
                        if (ir_ok) {
                            jit::IrOptConfig cfg{};
                            cfg.opt_type = true;
                            cfg.opt_licm = true;
                            cfg.opt_dce = true;
                            cfg.verify_ir = true;
                            std::string err;
                            ir_ok = jit::optimize_ir(ir, cfg) && jit::verify_ir(ir, &err);
                        }
                    }
                } else {
                    ir_ok = false;
                }
#endif
                check_arch("H2: dead pure push with live unboxed FP D-reg passes verify_ir & computes 3750.0",
                           val_ok && ir_ok);
            }

            // 21. M10 & #6 Negative Unit Tests: verify_ir must REJECT corrupted IR annotations
            {
                bool neg_ok = true;
#if defined(__aarch64__) && defined(__APPLE__)
                SCM fn_scm = v.eval_string(
                    "(begin "
                    "  (define (vneg-fn a b) "
                    "    (let loop ((i 0) (s 0)) "
                    "      (if (< i a) (loop (+ i 1) (+ s b)) s))) "
                    "  (vneg-fn 5 3) "
                    "  vneg-fn)");
                if (is_closure(fn_scm) && is_bytecode(as_obj<ClosureObj>(fn_scm)->bytecode)) {
                    ClosureObj* cl = as_obj<ClosureObj>(fn_scm);
                    BytecodeObj* bc = as_obj<BytecodeObj>(cl->bytecode);
                    std::unordered_map<BytecodeObj*, int> cmap;
                    cmap[bc] = 0;
                    jit::PrepassInfo info;
                    jit::IrFunc base_ir;
                    jit::IrOptConfig cfg{};
                    cfg.opt_type = true;
                    cfg.opt_licm = true;
                    cfg.opt_dce = true;
                    cfg.verify_ir = false;
                    std::string err;
                    bool built = jit::run_prepass(cl, bc, 0, cmap, {}, info) &&
                                 jit::build_ir(bc, info, bc->max_locals, bc->max_locals, base_ir) &&
                                 jit::optimize_ir(base_ir, cfg) &&
                                 jit::verify_ir(base_ir, &err);
                    neg_ok = built;

                    // (a) elide_cluster_guard set on a non-global/non-call instruction (e.g. OP_LOCAL_REF)
                    if (neg_ok) {
                        jit::IrFunc mut = base_ir;
                        bool mutated = false;
                        for (auto& blk : mut.blocks) {
                            for (auto& inst : blk.insts) {
                                if (inst.op == OP_LOCAL_REF && !inst.dead && !inst.skip_op) {
                                    inst.elide_cluster_guard = true;
                                    mutated = true;
                                    break;
                                }
                            }
                            if (mutated) break;
                        }
                        neg_ok = mutated && !jit::verify_ir(mut, &err);
                    }

                    // (b) const_fold_valid carrying an unrooted heap SCM
                    if (neg_ok) {
                        jit::IrFunc mut = base_ir;
                        bool mutated = false;
                        for (auto& blk : mut.blocks) {
                            for (auto& inst : blk.insts) {
                                if (inst.op == OP_LOCAL_REF && !inst.dead && !inst.skip_op) {
                                    inst.const_fold_valid = true;
                                    inst.const_fold_bits = SCM::from_obj(bc).bits;
                                    mutated = true;
                                    break;
                                }
                            }
                            if (mutated) break;
                        }
                        neg_ok = mutated && !jit::verify_ir(mut, &err);
                    }

                    // (c) Unbalanced dead=true on a single pure push without paired dead OP_POP
                    if (neg_ok) {
                        jit::IrFunc mut = base_ir;
                        bool mutated = false;
                        for (auto& blk : mut.blocks) {
                            for (auto& inst : blk.insts) {
                                if (jit::is_pure_producer_for_dce(inst.op) && !inst.dead && !inst.skip_op &&
                                    inst.sd_after != inst.sd_before) {
                                    inst.dead = true;
                                    mutated = true;
                                    break;
                                }
                            }
                            if (mutated) break;
                        }
                        neg_ok = mutated && !jit::verify_ir(mut, &err);
                    }

                    // (d) Orphan preheader_hoists attached to block 0 with non-existent loop_header_bb
                    if (neg_ok) {
                        jit::IrFunc mut = base_ir;
                        jit::IrHoistItem hi{};
                        hi.kind = jit::IrHoistKind::GuardClusterValid;
                        hi.loop_header_bb = 9999;
                        mut.blocks[0].preheader_hoists.push_back(hi);
                        neg_ok = !jit::verify_ir(mut, &err);
                    }

                    // (e) Bogus skip_op=true on an instruction not marked in prepass->skip_op_at
                    if (neg_ok) {
                        jit::IrFunc mut = base_ir;
                        bool mutated = false;
                        for (auto& blk : mut.blocks) {
                            for (auto& inst : blk.insts) {
                                if (!inst.skip_op) {
                                    inst.skip_op = true;
                                    mutated = true;
                                    break;
                                }
                            }
                            if (mutated) break;
                        }
                        neg_ok = mutated && !jit::verify_ir(mut, &err);
                    }

                    // (f) Out-of-range licm_hoist_slot on OP_GLOBAL_REF
                    if (neg_ok) {
                        jit::IrFunc mut = base_ir;
                        bool mutated = false;
                        for (auto& blk : mut.blocks) {
                            for (auto& inst : blk.insts) {
                                if (!inst.dead && !inst.skip_op) {
                                    inst.op = OP_GLOBAL_REF;
                                    inst.licm_hoist_slot = mut.num_licm_slots + 3;
                                    mutated = true;
                                    break;
                                }
                            }
                            if (mutated) break;
                        }
                        neg_ok = mutated && !jit::verify_ir(mut, &err);
                    }

                    // (g) const_fold_valid carrying an unrooted heap SCM pointer
                    if (neg_ok) {
                        jit::IrFunc mut = base_ir;
                        bool mutated = false;
                        for (auto& blk : mut.blocks) {
                            for (auto& inst : blk.insts) {
                                if (!inst.dead && !inst.skip_op) {
                                    inst.op = OP_LOCAL_REF;
                                    inst.const_fold_valid = true;
                                    inst.const_fold_bits = SCM::from_obj(bc).bits;
                                    mutated = true;
                                    break;
                                }
                            }
                            if (mutated) break;
                        }
                        neg_ok = mutated && !jit::verify_ir(mut, &err);
                    }

                    // (h) Out-of-range GlobalIdx on OP_GLOBAL_REF
                    if (neg_ok) {
                        jit::IrFunc mut = base_ir;
                        bool mutated = false;
                        for (auto& blk : mut.blocks) {
                            for (auto& inst : blk.insts) {
                                if (!inst.dead && !inst.skip_op) {
                                    inst.op = OP_GLOBAL_REF;
                                    inst.word0 = enc_u24(OP_GLOBAL_REF, static_cast<uint32_t>(bc->globals.size() + 7));
                                    mutated = true;
                                    break;
                                }
                            }
                            if (mutated) break;
                        }
                        neg_ok = mutated && !jit::verify_ir(mut, &err);
                    }
                } else {
                    neg_ok = false;
                }
#endif
                check_arch("M10/#6/JIT-H4: verify_ir rejects corrupted guards, heap const_fold, unbalanced dead, orphan hoist, bogus skip_op, bad unbox & OOB global",
                           neg_ok);
            }

            // 22. H3 Regression: ReadDepthGuard must not leak g_read_depth on repeated caught deep-read / stack-overflow
            {
                SCM r = v.eval_string(
                    "(let ((deep (string-append (make-string 2200 #\\() \"1\" (make-string 2200 #\\)))) "
                    "      (errs 0)) "
                    "  (do ((i 0 (+ i 1))) ((= i 12)) "
                    "    (catch #t "
                    "      (lambda () (read (open-input-string deep))) "
                    "      (lambda (k . a) (set! errs (+ errs 1))))) "
                    "  (and (= errs 12) "
                    "       (equal? (read (open-input-string \"((1 2) (3 4))\")) '((1 2) (3 4)))))");
                check_arch("H3: ReadDepthGuard recovers cleanly after repeated deep read errors", r == SCM_BOOL_T);
            }

            // 23. H4 Regression: nested eval/apply callout restores active_base cleanly for make-stack
            {
                SCM r = v.eval_string(
                    "(begin "
                    "  (debug-enable 'debug) "
                    "  (define (h4-outer x) "
                    "    (let ((v (eval `(+ ,x 10) (interaction-environment)))) "
                    "      (let ((st (make-stack #t))) "
                    "        (list v (stack? st) (> (stack-length st) 0))))) "
                    "  (let ((res (h4-outer 32))) "
                    "    (debug-disable 'debug) "
                    "    (equal? res '(42 #t #t))))");
                check_arch("H4: nested eval callout restores active_base cleanly for make-stack", r == SCM_BOOL_T);
            }

            // 24. M5 Regression: named-let HOF lambda matcher rejects duplicate formals (throws error) and runs normal HOFs
            {
                SCM r = v.eval_string(
                    "(begin "
                    "  (use-modules (srfi srfi-1)) "
                    "  (let ((r1 (catch #t "
                    "              (lambda () "
                    "                (primitive-eval "
                    "                  '(let loop ((n 3)) "
                    "                     (if (= n 0) "
                    "                         (fold (lambda (x x) x) 0 '(1 2 3)) "
                    "                         (loop (- n 1)))))) "
                    "              (lambda (k . a) 'caught-dup-formal))) "
                    "        (r2 (let loop ((n 3)) "
                    "              (if (= n 0) "
                    "                  (map (lambda (x) (+ x 10)) '(1 2 3)) "
                    "                  (loop (- n 1)))))) "
                    "    (and (eq? r1 'caught-dup-formal) (equal? r2 '(11 12 13)))))");
                check_arch("M5: named-let HOF lambda matcher rejects duplicate formals and runs normal HOFs", r == SCM_BOOL_T);
            }

            // 25. R2 Regression: BigInt::gcd on extreme multi-limb worst-case Fibonacci Lehmer inputs
            {
                auto make_fib_pair = [](int steps) -> std::pair<BigInt, BigInt> {
                    BigInt a(int64_t{1}), b(int64_t{1});
                    for (int i = 0; i < steps; ++i) {
                        BigInt c = BigInt::add(a.view(), b.view());
                        a = std::move(b);
                        b = std::move(c);
                    }
                    return {std::move(a), std::move(b)};
                };
                // 70+ limbs (~6500 Fib steps), 140+ limbs (~13000 Fib steps) -> exercises lehmer_step64,
                // lehmer_step64_raw (with 2^62 clamp), and lehmer_step_auto!
                auto [f1, f2] = make_fib_pair(6500);
                auto [g1, g2] = make_fib_pair(13000);
                BigInt d = BigInt::add_ui(BigInt::ui_pow_ui(3, 1800), 7);
                BigInt df1 = BigInt::mul(d.view(), f1.view());
                BigInt df2 = BigInt::mul(d.view(), f2.view());
                BigInt gcd_f = BigInt::gcd(f1.view(), f2.view());
                BigInt gcd_g = BigInt::gcd(g1.view(), g2.view());
                BigInt gcd_df = BigInt::gcd(df1.view(), df2.view());
                bool ok = (f2.size() >= 70) && (g2.size() >= 140) &&
                          (BigInt::cmp(gcd_f, BigInt(int64_t{1})) == 0) &&
                          (BigInt::cmp(gcd_g, BigInt(int64_t{1})) == 0) &&
                          (BigInt::cmp(gcd_df, d) == 0);
                check_arch("R2: BigInt::gcd handles 70..140+ limb worst-case Fibonacci Lehmer inputs", ok);
            }

            // 26. A3 Regression: exact-capacity (4096-byte) display into buffered pipe must not flush/throw inside NoGcScope
            {
                SCM r = v.eval_string(
                    "(dynamic-wind "
                    "  (lambda () (sigaction SIGPIPE SIG_IGN)) "
                    "  (lambda () "
                    "    (let* ((p (pipe)) (in (car p)) (out (cdr p)) "
                    "           (s (make-string 4096 #\\a))) "
                    "      (setvbuf out _IOFBF 4096) "
                    "      (close-port in) "
                    "      (let* ((e1 (catch 'system-error "
                    "                   (lambda () (display s out) (force-output out) 'no-err) "
                    "                   (lambda (k . a) k))) "
                    "             (e2 (catch 'system-error (lambda () (close-port out)) (lambda (k . a) k)))) "
                    "        (eq? e1 'system-error)))) "
                    "  (lambda () (sigaction SIGPIPE #f)))");
                check_arch("A3: exact write_buf capacity display on broken pipe throws system-error outside NoGcScope",
                           r == SCM_BOOL_T);
            }

            // 27. A2 Regression: DynWindTxn rolls back current-module on compile/syntax error inside (eval expr mod)
            {
                SCM r = v.eval_string(
                    "(let ((orig (current-module)) "
                    "      (tmp (make-module 31))) "
                    "  (let ((err (catch #t "
                    "               (lambda () (eval '(if) tmp)) "
                    "               (lambda (k . a) 'caught)))) "
                    "    (and (eq? err 'caught) (eq? (current-module) orig))))");
                check_arch("A2: DynWindTxn restores current-module when eval fails to compile in target module",
                           r == SCM_BOOL_T);
            }

            // 28. B1 Regression: unified named-let inlining with case/cond/let* + outer local mutation across VM & JIT
            {
                SCM r = v.eval_string(
                    "(begin "
                    "  (define (b1-fn n) "
                    "    (let ((acc 0)) "
                    "      (let loop ((i n) (k 0)) "
                    "        (cond "
                    "          ((<= i 0) (+ acc k)) "
                    "          (else "
                    "            (let* ((m (modulo i 3))) "
                    "              (case m "
                    "                ((0) (set! acc (+ acc 2)) (loop (- i 1) (+ k 1))) "
                    "                ((1) (set! acc (+ acc 3)) (loop (- i 1) (+ k 2))) "
                    "                (else (loop (- i 1) (+ k 5)))))))))) "
                    "  (let ((first (b1-fn 12)) (last 0)) "
                    "    (do ((t 0 (+ t 1))) ((= t 50)) (set! last (b1-fn 12))) "
                    "    (and (= first 52) (= last 52))))");
                check_arch("B1: unified named-let with case/cond/let* and outer set! matches across VM and JIT",
                           r == SCM_BOOL_T);
            }

            // 29. B2 Regression: 2-list SRFI-1 map raises wrong-type-arg on mid-loop set-cdr! improper tail even if map is rebound
            {
                SCM r = v.eval_string(
                    "(begin "
                    "  (use-modules (srfi srfi-1)) "
                    "  (let ((orig-map map)) "
                    "    (dynamic-wind "
                    "      (lambda () #f) "
                    "      (lambda () "
                    "        (let ((l1 (list 1 2)) (l2 (list 10 20))) "
                    "          (catch 'wrong-type-arg "
                    "            (lambda () "
                    "              (map (lambda (x y) "
                    "                     (if (= x 1) "
                    "                         (begin (set-cdr! (cdr l1) 'bad) "
                    "                                (set! map (lambda args 'rebound-wrong)))) "
                    "                     (+ x y)) "
                    "                   l1 l2)) "
                    "            (lambda (k . a) 'caught-wta)))) "
                    "      (lambda () (set! map orig-map)))))");
                check_arch("B2: 2-list SRFI-1 map raises wrong-type-arg on mid-loop improper tail without dropping acc",
                           r == v.make_symbol("caught-wta"));
            }

            // 30. B4 Regression: decode_struct_slot bounds-checks malformed/shortened vtable layouts without OOB read
            {
                v.eval_string(
                    "(define b4-vt (make-vtable-vtable \"pw\" 0)) "
                    "(define b4-my-vt (make-struct b4-vt 0 (make-struct-layout \"pwpwuw\") (lambda (s p) #f))) "
                    "(define b4-inst (make-struct b4-my-vt 0 'a 'b 99))");
                SCM vt_scm = v.eval_string("b4-my-vt");
                SCM short_lay = v.eval_string("(make-struct-layout \"pw\")");
                auto* vto = as_obj<StructObj>(vt_scm);
                vto->slots.set_scm(v.heap(), vto, 0, short_lay);
                struct_notify_slot_mutated(vto, 0, short_lay);
                SCM r = v.eval_string(
                    "(let ((e1 (catch #t (lambda () (struct-ref b4-inst 1)) (lambda (k . a) 'err-ref))) "
                    "      (e2 (catch #t (lambda () (struct-set! b4-inst 1 'z)) (lambda (k . a) 'err-set)))) "
                    "  (and (eq? (struct-ref b4-inst 0) 'a) (eq? e1 'err-ref) (eq? e2 'err-set)))");
                auto* inst_obj = as_obj<StructObj>(v.eval_string("b4-inst"));
                auto d_oob = decode_struct_slot(inst_obj, "pw", 1);
                auto d_odd = decode_struct_slot(inst_obj, "p", 0);
                auto d_ok = decode_struct_slot(inst_obj, "pw", 0);
                bool ok = (r == SCM_BOOL_T) && !d_oob.has_value() && !d_odd.has_value() &&
                          d_ok.has_value() && d_ok->type == 'p' && d_ok->prot == 'w';
                check_arch("B4: decode_struct_slot safely bounds-checks mutated/malformed vtable layout without OOB read",
                           ok);
            }

            // 31. B5 Regression: unread-char at offset 0 on r+ file port + reentrant truncated-print depth cap
            {
                SCM r = v.eval_string(
                    "(let* ((path (string-append \"/tmp/guile_cpp_b5_\" (number->string (getpid)) \".txt\")) "
                    "       (w (open-file path \"w\"))) "
                    "  (display \"hello\" w) (close-port w) "
                    "  (let ((p (open-file path \"r+\"))) "
                    "    (unread-char #\\Z p) "
                    "    (write-char #\\X p) "
                    "    (force-output p) "
                    "    (close-port p)) "
                    "  (let* ((rd (open-file path \"r\")) "
                    "         (line (read-char rd))) "
                    "    (close-port rd) "
                    "    (delete-file path) "
                    "    (let* ((vt (make-vtable-vtable \"pw\" 0)) "
                    "           (rec-vt (make-struct vt 0 (make-struct-layout \"pw\") "
                    "                     (lambda (s port) (truncated-print s #:port port #:width 20)))) "
                    "           (rec-inst (make-struct rec-vt 0 1)) "
                    "           (out (call-with-output-string "
                    "                  (lambda (port) (truncated-print rec-inst #:port port #:width 20))))) "
                    "      (and (char=? line #\\X) (string? out) (> (string-length out) 0)))))");
                check_arch("B5: unread-char on r+ port rewinds cleanly and truncated-print caps reentrant depth",
                           r == SCM_BOOL_T);
            }

            // 32. JIT-H1 Regression: non-looping sibling helper called in hot pure loop obeys global redefinition
            {
                SCM r = v.eval_string(
                    "(begin "
                    "  (define (h1-leaf x) (+ x 1)) "
                    "  (define (h1-step x) (h1-leaf x)) "
                    "  (define (h1-loop n acc) "
                    "    (if (= n 0) acc (h1-loop (- n 1) (+ acc (h1-step n))))) "
                    "  (let ((r1 0)) "
                    "    (do ((k 0 (+ k 1))) ((= k 30)) (set! r1 (h1-loop 20 0))) "
                    "    (set! h1-leaf (lambda (x) (+ x 10))) "
                    "    (let ((r2 (h1-loop 20 0))) "
                    "      (and (= r1 230) (= r2 410)))))");
                check_arch("JIT-H1: non-looping cluster sibling observes global rebind via member_has_loop()",
                           r == SCM_BOOL_T);
            }

            // 33. Campaign 3 W1 (R4/R9): Non-LIFO ScopedSkipStackRange unlink & SafeArgSpan(nullptr, n) normalization
            {
                ScopedSkipStackRange s1;
                ScopedSkipStackRange s2;
                int dummy1 = 0, dummy2 = 0;
                s1.activate(v.heap(), reinterpret_cast<uintptr_t>(&dummy1), reinterpret_cast<uintptr_t>(&dummy1 + 1));
                s2.activate(v.heap(), reinterpret_cast<uintptr_t>(&dummy2), reinterpret_cast<uintptr_t>(&dummy2 + 1));
                // Deactivate out of LIFO order: s1 before s2!
                s1.deactivate();
                bool only_s2 = (v.heap().top_skip_stack_range() == &s2.range && s2.range.next == nullptr);
                s2.deactivate();
                bool none_left = (v.heap().top_skip_stack_range() == nullptr);
                SafeArgSpan null_span(v.heap(), nullptr, 5);
                null_span.materialize();
                bool span_ok = (null_span.size() == 0);
                check_arch("C3-W1: Non-LIFO ScopedSkipStackRange unlinks cleanly and SafeArgSpan(nullptr, n) normalizes to 0",
                           only_s2 && none_left && span_ok);
            }

            // 34. Campaign 3 W1 (R5/R7): recycle_dead_fluids compacts dyn_states_ even when fluids_ is empty (no UAF)
            {
                int stack_anchor = 0;
                VM mini;
                mini.init(&stack_anchor, false);
                // Allocate & drop a DynamicStateObj while fluids_ is empty, then Major GC
                {
                    volatile SCM tmp = mini.heap().alloc_scm<DynamicStateObj>();
                    (void)tmp;
                }
                mini.heap().collect();
                // Now allocate a FluidObj (making fluids_ non-empty) and run Major GC again -> would UAF before fix!
                {
                    HandleScope hs(mini.heap());
                    Handle h_f = hs.create(mini.make_fluid(SCM::from_fixnum(7)));
                    mini.heap().collect();
                    (void)h_f;
                }
                check_arch("C3-W1: recycle_dead_fluids compacts dyn_states_ cleanly when fluids_ is empty", true);
            }

            // 35. Campaign 3 W1 (R7/R17): cyclic weak bucket preserves live count, bumps structural_epoch,
            //     and pre-boot the-root-module has fast_all_pw_set=false
            {
                HandleScope hs(v.heap());
                Handle h_wt = hs.create(v.make_hashtable(7, WeakKind::KeyAlist));
                auto* ht = as_obj<HashTableObj>(h_wt.get());
                auto fx = [](int64_t n) { return RootedScm::from_rooted(SCM::from_fixnum(n)); };
                Handle h_live_k = hs.create(v.cons(fx(1), fx(2)));
                hash_set(h_wt.get(), h_live_k.get(), SCM::from_fixnum(100), HashMode::Eq);
                // Insert a 2-node cyclic dead chain into an empty bucket inside a noinline frame
                // so ASan's conservative stack scanner does not pin the dead keys on main()'s stack.
                auto attach_dead_cycle = [&]() __attribute__((noinline)) {
                    HandleScope hs_dead(v.heap());
                    Handle h_dk1 = hs_dead.create(v.cons(fx(9), fx(9)));
                    Handle h_dk2 = hs_dead.create(v.cons(fx(8), fx(8)));
                    Handle h_e1 = hs_dead.create(v.cons(h_dk1, fx(1)));
                    Handle h_e2 = hs_dead.create(v.cons(h_dk2, fx(2)));
                    Handle h_p2 = hs_dead.create(v.cons(h_e2, SCM_EOL_R));
                    Handle h_p1 = hs_dead.create(v.cons(h_e1, h_p2));
                    set_cdr(h_p2, h_p1); // cycle!
                    auto* ht_inner = as_obj<HashTableObj>(h_wt.get());
                    size_t bi = is_pair(ht_inner->buckets[0]) ? 1 : 0;
                    ht_inner->buckets.set(v.heap(), ht_inner, bi, h_p1.get());
                    ht_inner->count += 2;
                };
                attach_dead_cycle();
                auto scrub_stack = []() __attribute__((noinline)) {
                    volatile uint64_t zeros[128]{};
                    (void)zeros[0];
                };
                scrub_stack();
                uint32_t ep_before = as_obj<HashTableObj>(h_wt.get())->structural_epoch;
                v.heap().collect();
                ht = as_obj<HashTableObj>(h_wt.get());
                bool count_ok = (ht->count == 1);
                bool ep_ok = (ht->structural_epoch > ep_before);
                bool live_ok = (hash_ref(h_wt.get(), h_live_k.get(), SCM_BOOL_F, HashMode::Eq) == SCM::from_fixnum(100));
                SCM root_mod = as_obj<VariableObj>(v.the_root_module_var)->value;
                bool root_mod_ok = is_struct(root_mod) && ModuleView::try_from(v, root_mod).has_value();
                check_arch("C3-W1: cyclic weak bucket preserves count & bumps structural_epoch; the-root-module validated",
                           count_ok && ep_ok && live_ok && root_mod_ok);
            }

            // 36. Campaign 3 W6 (R118/R119): BigInt::powm & BigInt::to_string Release-mode runtime guards
            {
                auto throws_inv = [](auto fn) -> bool {
                    try { fn(); return false; } catch (const std::invalid_argument&) { return true; }
                };
                BigInt b2(int64_t(2)), b3(int64_t(3)), b0(int64_t(0)), bm6(int64_t(-6)), bm3(int64_t(-3)), b7(int64_t(7)), b42(int64_t(42));
                bool ok = throws_inv([&]() { (void)BigInt::powm(b2, b3, b0); }) &&
                          throws_inv([&]() { (void)BigInt::powm(b2, b3, bm6); }) &&
                          throws_inv([&]() { (void)BigInt::powm(b2, bm3, b7); }) &&
                          throws_inv([&]() { (void)BigInt::to_string(b42, 0); }) &&
                          throws_inv([&]() { (void)BigInt::to_string(b42, 1); }) &&
                          throws_inv([&]() { (void)BigInt::to_string(b42, -1); }) &&
                          throws_inv([&]() { (void)BigInt::to_string(b42, 37); }) &&
                          throws_inv([&]() { (void)BigInt::to_string(b42, -37); }) &&
                          throws_inv([&]() { (void)BigInt::to_string(b42, std::numeric_limits<int>::min()); }) &&
                          BigInt::to_string(b42, -16) == "2A" &&
                          BigInt::to_string(b42, 16) == "2a";
                check_arch("C3-W6: BigInt::powm and BigInt::to_string validate invalid modulus/exponent/radix at runtime", ok);
            }

            // 37. Long-term Hardening: ThreadExecStateGuard whole-struct swap & GC-rooting of suspended parent ExecAct
            {
                HandleScope hs(v.heap());
                auto fx = [](int64_t n) { return RootedScm::from_rooted(SCM::from_fixnum(n)); };
                Handle h_child_thr = hs.create(v.heap().alloc_scm<ThreadObj>());
                Handle h_child_ds = hs.create(v.make_dynamic_state(v.current_dyn_state));
                // Attach a live parent ExecAct holding a freshly allocated pair ONLY reachable via parent act_top!
                VM::ExecAct parent_act{};
                parent_act.prev = v.act_top;
                parent_act.reentry_val = v.cons(fx(777), fx(888));
                v.act_top = &parent_act;
                v.pending_throw_hit_barrier = true;
                v.thread_base_fp = 12345;
                bool child_clean = false;
                {
                    VM::ThreadExecStateGuard guard(
                        v,
                        ThreadExecState::make_child(h_child_thr.get(), h_child_ds.get(), v.next_stack_epoch++, 99999));
                    child_clean = (v.act_top == nullptr) &&
                                  !v.pending_throw_hit_barrier &&
                                  (v.thread_base_fp == 99999) &&
                                  (v.current_thread_ == h_child_thr.get());
                    // Trigger Major GC while parent ThreadExecState is suspended in saved_thread_states_!
                    v.heap().collect();
                }
                bool restored = (v.act_top == &parent_act) &&
                                v.pending_throw_hit_barrier &&
                                (v.thread_base_fp == 12345) &&
                                is_pair(parent_act.reentry_val) &&
                                (car(parent_act.reentry_val) == SCM::from_fixnum(777)) &&
                                (cdr(parent_act.reentry_val) == SCM::from_fixnum(888));
                // Restore original VM fields
                v.act_top = parent_act.prev;
                v.pending_throw_hit_barrier = false;
                v.thread_base_fp = 0;
                check_arch("Hardening: ThreadExecStateGuard swaps whole state & GC-roots suspended parent ExecAct",
                           child_clean && restored);
            }

            // 38. Long-term Hardening: runtime_views.hpp CheckedViews reject forged 'u'-slot structs, bad caches & cycles
            {
                HandleScope hs(v.heap());
                Handle h_forged = hs.create(v.eval_string("(make-struct (make-vtable \"uwuwuwuw\") 0 4096 8192 12288 16384)"));
                bool mod_rejected = !ModuleView::try_from(v, h_forged.get()).has_value();
                bool cls_rejected = !GoopsClassView::try_from(h_forged.get()).has_value();
                bool u_slot_blocked = !struct_slot_is_scm(as_obj<StructObj>(h_forged.get()), 0) &&
                                      struct_slot_is_u64(as_obj<StructObj>(h_forged.get()), 0) &&
                                      struct_read_scm_slot(as_obj<StructObj>(h_forged.get()), 0, SCM_BOOL_F).is_false() &&
                                      (struct_read_u64_slot(as_obj<StructObj>(h_forged.get()), 0) == 4096ULL) &&
                                      !struct_write_scm_slot(v.heap(), as_obj<StructObj>(h_forged.get()), 0, SCM_BOOL_T);
                Handle h_trunc = hs.create(v.eval_string("'(a b 1)"));
                Handle h_neg = hs.create(v.eval_string("'(a b -2 #())"));
                Handle h_good = hs.create(v.eval_string("'(a b 2 #())"));
                bool mc_ok = !MethodCacheView::try_from(h_trunc.get()).has_value() &&
                             !MethodCacheView::try_from(h_neg.get()).has_value() &&
                             MethodCacheView::try_from(h_good.get()).has_value() &&
                             (MethodCacheView::try_from(h_good.get())->n_specialized() == 2);
                Handle h_cyc = hs.create(v.eval_string("(let ((p (list 1 2 3))) (set-cdr! (cddr p) p) p)"));
                int cyc_steps = 0;
                for (CheckedListIter it(h_cyc.get()); it.has_next(); it.advance()) ++cyc_steps;
                bool cyc_ok = (cyc_steps > 0 && cyc_steps <= 10);
                check_arch("Hardening: CheckedViews reject forged 'u'-slot structs, bad method caches & cyclic lists",
                           mod_rejected && cls_rejected && u_slot_blocked && mc_ok && cyc_ok);
            }

            // 39. Long-term Hardening: centralized VM::invalidate_* epoch coupling & guard_cpp_exceptions translation
            {
                uint64_t m0 = v.module_epoch, f0 = v.fast_sym_epoch, j0 = v.jit_epoch, g0 = v.goops_class_epoch, mm0 = v.macro_memo_epoch;
                v.invalidate_module_graph(false);
                bool mod_inv = (v.module_epoch == m0 + 1) && (v.fast_sym_epoch == f0 + 1) && (v.jit_epoch == j0 + 1);
                v.invalidate_goops_classes();
                bool goops_inv = (v.goops_class_epoch == g0 + 1) && (v.jit_epoch == j0 + 2);
                v.invalidate_macro_memo();
                bool macro_inv = (v.macro_memo_epoch == mm0 + 1);
                auto catches_key = [&](auto fn, SCM expected_key) -> bool {
                    try {
                        v.guard_cpp_exceptions("test", fn);
                        return false;
                    } catch (const SchemeThrow& ex) {
                        return ex.key == expected_key;
                    }
                };
                bool exc_ok = catches_key([]() { throw std::overflow_error("ovf"); }, v.sym_numerical_overflow) &&
                              catches_key([]() { throw std::bad_alloc(); }, v.sym_out_of_range) &&
                              catches_key([]() { throw std::length_error("len"); }, v.sym_out_of_range) &&
                              catches_key([]() { throw std::invalid_argument("bad"); }, v.sym_misc_error);
                check_arch("Hardening: centralized VM::invalidate_* epoch coupling & unified guard_cpp_exceptions",
                           mod_inv && goops_inv && macro_inv && exc_ok);
            }

            // 40. Sibling Hardening: VTableView, SoftPortView, GoopsGenericView, GoopsMethodView & self-slot write guard
            {
                HandleScope hs(v.heap());
                Handle h_vt = hs.create(v.eval_string("(make-vtable \"pwuw\")"));
                Handle h_inst = hs.create(v.eval_string("(let ((vt (make-vtable \"pwuw\"))) (make-struct vt 0 'hi 99))"));
                bool vt_ok = VTableView::try_from(v, h_vt.get()).has_value() &&
                             !VTableView::try_from(v, h_inst.get()).has_value();
                // Self slot ('s', slot 1 on vtable) must be readable as SCM, rejected by struct_write_scm_slot,
                // and accepted ONLY by struct_write_self_slot!
                auto* vto = as_obj<StructObj>(h_vt.get());
                bool self_slot_ok = struct_slot_is_scm_readable(vto, VTABLE_INDEX_VTABLE) &&
                                    !struct_slot_is_scm_writable(vto, VTABLE_INDEX_VTABLE) &&
                                    struct_slot_is_self(vto, VTABLE_INDEX_VTABLE) &&
                                    !struct_write_scm_slot(v.heap(), vto, VTABLE_INDEX_VTABLE, SCM_BOOL_F) &&
                                    struct_write_self_slot(v.heap(), vto, VTABLE_INDEX_VTABLE, h_vt.get());
                Handle h_sp = hs.create(v.eval_string(
                    "(make-soft-port (vector (lambda (c) #t) #f #f (lambda () #\\a) #f) \"r+\")"));
                auto spv = SoftPortView::try_from(as_obj<PortObj>(h_sp.get()));
                bool sp_ok = spv.has_value() &&
                             spv->write_char_cb(v).is_true() &&
                             spv->write_string_cb(v).is_false() &&
                             spv->read_char_cb(v).is_true() &&
                             !SoftPortView::try_from(as_obj<PortObj>(v.current_output_port())).has_value();
                Handle h_gf = hs.create(v.eval_string(
                    "(begin (use-modules (oop goops)) (define-generic __h40-gf) (define-method (__h40-gf (x <integer>)) x) __h40-gf)"));
                Handle h_m = hs.create(v.eval_string("(car (generic-function-methods __h40-gf))"));
                bool goops_views_ok = GoopsGenericView::try_from(v, h_gf.get()).has_value() &&
                                      !GoopsGenericView::try_from(v, h_inst.get()).has_value() &&
                                      GoopsMethodView::try_from(v, h_m.get()).has_value() &&
                                      !GoopsMethodView::try_from(v, h_gf.get()).has_value();
                check_arch("Sibling Hardening: VTableView/SoftPortView/GoopsGenericView/GoopsMethodView & self-slot guard",
                           vt_ok && self_slot_ok && sp_ok && goops_views_ok);
            }

            // 41. Sibling Hardening: PairObj::extra invalidates module/symbol/JIT epochs on raw set_car/set_cdr
            {
                HandleScope hs(v.heap());
                Handle h_mod = hs.create(v.eval_string(
                    "(let ((m (make-module 31)) (m2 (make-module 31))) "
                    "  (module-define! m 'p41-sym 111) "
                    "  (set-module-uses! m (list m2)) m)"));
                auto mv = ModuleView::try_from(v, h_mod.get());
                bool ok = mv.has_value();
                if (ok) {
                    Handle h_sym = hs.create(v.make_symbol("p41-sym"));
                    Handle h_h = hs.create(hash_get_handle(mv->obarray(), h_sym.get(), HashMode::Eq));
                    Handle h_uses = hs.create(mv->uses());
                    ok = is_pair(h_h.get()) && is_pair(h_uses.get()) &&
                         ((as_obj<PairObj>(h_h.get())->extra & PAIR_FLAG_OBARRAY_ENTRY) != 0) &&
                         ((as_obj<PairObj>(h_uses.get())->extra & PAIR_FLAG_MOD_USES_CELL) != 0);
                    if (ok) {
                        uint32_t dep0 = as_obj<SymbolObj>(h_sym.get())->def_epoch;
                        Handle h_nv = hs.create(v.make_variable(SCM::from_fixnum(222)));
                        set_cdr(h_h, h_nv);
                        bool handle_bumped = (as_obj<SymbolObj>(h_sym.get())->def_epoch > dep0);
                        uint64_t mep0 = v.module_epoch, jep0 = v.jit_epoch;
                        Handle h_m3 = hs.create(v.eval_string("(make-module 31)"));
                        set_car(h_uses, h_m3);
                        bool uses_bumped = (v.module_epoch > mep0) && (v.jit_epoch > jep0);
                        ok = handle_bumped && uses_bumped;
                    }
                }
                check_arch("Sibling Hardening: PairObj::extra tracks obarray handle & module-uses mutations", ok);
            }

            // 42. Sibling Hardening: CompactStruct vs full StructObj unified layout decoding (no speculative per-instance flags)
            {
                HandleScope hs(v.heap());
                Handle h_vt = hs.create(v.eval_string("(make-vtable \"pwpw\")"));
                SCM init2[2] = {SCM::from_fixnum(1), SCM::from_fixnum(2)};
                Handle h_compact = hs.create(make_struct_raw(h_vt.get(), 0, init2, 2));
                Handle h_full = hs.create(make_struct_impl(h_vt.get(), 0, v.list2(ImmScm(init2[0]), ImmScm(init2[1]))));
                auto* cs = as_obj<StructObj>(h_compact.get());
                auto* fs = as_obj<StructObj>(h_full.get());
                bool ok = cs->is_compact() && !fs->is_compact() &&
                          struct_ref(h_compact.get(), 0) == SCM::from_fixnum(1) &&
                          struct_ref(h_full.get(), 1) == SCM::from_fixnum(2);
                struct_set(h_compact.get(), 0, SCM::from_fixnum(42));
                ok = ok && struct_ref(h_compact.get(), 0) == SCM::from_fixnum(42);
                check_arch("Sibling Hardening: CompactStruct & full StructObj unified checked layout ref/set", ok);
            }

            // 43. Round-2 Hardening: OperatorVTableView & cycle/malformed-safe safe_assq_opt
            {
                HandleScope hs(v.heap());
                Handle h_plain = hs.create(v.eval_string("(make-vtable \"pwpw\")"));
                Handle h_op_cls = hs.create(v.eval_string(
                    "(make-class-object (@ (guile) <operator-class>) \"pwpw\")"));
                bool plain_rej = !OperatorVTableView::try_from_vtable(h_plain.get()).has_value();
                auto opv = OperatorVTableView::try_from_vtable(h_op_cls.get());
                Handle h_fn = hs.create(v.eval_string("(lambda (self x) (+ x 1))"));
                Handle h_set = hs.create(v.eval_string("(lambda (self x y) y)"));
                bool op_ok = opv.has_value() &&
                             opv->set_procedure(v.heap(), h_fn.get()) &&
                             opv->procedure() == h_fn.get() &&
                             opv->set_setter(v.heap(), h_set.get()) &&
                             opv->setter() == h_set.get();
                // Cyclic and malformed alists must never hang or throw in safe_assq_opt
                Handle h_cyc = hs.create(v.eval_string(
                    "(let ((a (list (cons 'k1 1) 'bad (cons 'k2 2)))) (set-cdr! (cddr a) a) a)"));
                SCM hit = safe_assq_opt(v.make_symbol("k2"), h_cyc.get());
                SCM miss = safe_assq_opt(v.make_symbol("missing"), h_cyc.get());
                bool assq_ok = is_pair(hit) && cdr(hit) == SCM::from_fixnum(2) && miss.is_false();
                check_arch("Round-2 Hardening: OperatorVTableView checked slot access & safe_assq_opt on cyclic/malformed alists",
                           plain_rej && op_ok && assq_ok);
            }

            // 44. Round-2 Hardening: PortPos::advance_bulk parity/saturation, list_n_rooted, SmobObj::children_swept
            {
                long line = 0, col = -5;
                PortPos::advance_char(line, col, '\t');
                bool neg_tab_ok = (line == 0 && col == 0);
                line = std::numeric_limits<long>::max();
                col = std::numeric_limits<long>::max() - 2;
                PortPos::advance_bulk(line, col, "abcdef");
                bool sat_ok = (col == std::numeric_limits<long>::max());
                line = 0; col = 0;
                PortPos::advance_bulk(line, col, "12345678\nabc\t\b\a!");
                // After "12345678\n": line=1, col=0; "abc": col=3; '\t': col=8; '\b': col=7; '\a': col=7; '!': col=8
                bool ctrl_ok = (line == 1 && col == 8);
                // list_n_rooted protects stack-aliased SCMs even under forced GC
                SCM vals[3] = {SCM::from_fixnum(10), SCM::from_fixnum(20), SCM::from_fixnum(30)};
                SCM lst = v.list_n_rooted(vals, 3);
                bool list_ok = is_pair(lst) && car(lst) == SCM::from_fixnum(10) &&
                               car(cdr(lst)) == SCM::from_fixnum(20) &&
                               car(cdr(cdr(lst))) == SCM::from_fixnum(30) &&
                               cdr(cdr(cdr(lst))).is_null();
                bool smob_opt_ok = (v.smob_info_opt(999999) == nullptr);
                check_arch("Round-2 Hardening: PortPos::advance_bulk saturation/ctrl, list_n_rooted & smob_info_opt",
                           neg_tab_ok && sat_ok && ctrl_ok && list_ok && smob_opt_ok);
            }

            // 45. Round-2 Hardening: compiled_fast_ids, jit_leaf_no_gc split & scm_append_bang disjoint validation
            {
                HandleScope hs(v.heap());
                SCM f = v.eval_string("(lambda (x) (+ x 1))");
                bool cfi_ok = is_closure(f);
                if (cfi_ok) {
                    v.call1(f, SCM::from_fixnum(5));
                    auto* cl = as_obj<ClosureObj>(f);
                    cfi_ok = is_bytecode(cl->bytecode);
                    if (cfi_ok) {
                        auto* bc = as_obj<BytecodeObj>(cl->bytecode);
                        cfi_ok = (bc->compiled_fast_ids.size() == bc->global_syms.size()) &&
                                 !bc->compiled_fast_ids.empty() &&
                                 (bc->compiled_fast_ids[0] != 0);
                    }
                }
                // Non-allocating leaf (eq?) must have jit_leaf_no_gc=true; allocating leaf (make-string) must be false!
                SCM eq_v = v.lookup("eq?");
                SCM ms_v = v.lookup("make-string");
                bool nogc_split_ok = is_variable(eq_v) && is_subr(as_obj<VariableObj>(eq_v)->value) &&
                                     as_obj<SubrObj>(as_obj<VariableObj>(eq_v)->value)->jit_leaf_no_gc &&
                                     is_variable(ms_v) && is_subr(as_obj<VariableObj>(ms_v)->value) &&
                                     !as_obj<SubrObj>(as_obj<VariableObj>(ms_v)->value)->jit_leaf_no_gc;
                // scm_append_bang must reject shared-suffix non-last lists without mutating either list
                Handle h_shared = hs.create(v.eval_string("(list 1 2)"));
                ScmRootVec bad_items(v.heap());
                bad_items.push_back(h_shared.get());
                bad_items.push_back(h_shared.get());
                bad_items.push_back(SCM_EOL);
                bool append_bang_ok = false;
                try {
                    (void)v.scm_append_bang(bad_items, "test-append!");
                } catch (const SchemeThrow&) {
                    append_bang_ok = (scm_ilength(h_shared.get()) == 2);
                }
                check_arch("Round-2 Hardening: compiled_fast_ids, jit_leaf_no_gc split & scm_append_bang",
                           cfi_ok && nogc_split_ok && append_bang_ok);
            }

            // 46. Single-Source-of-Truth bytecode_ops.def invariants, bc_check_macro_is_memoized & leaf GC split
            {
                HandleScope hs(v.heap());
                SCM f = v.eval_string("(lambda (xs) (map (lambda (x) (+ x 1)) xs))");
                bool ops_ok = is_closure(f);
                if (ops_ok) {
                    Handle h_xs = hs.create(v.eval_string("'(1 2 3)"));
                    SCM res = v.call1(f, h_xs.get());
                    auto* cl = as_obj<ClosureObj>(f);
                    ops_ok = is_bytecode(cl->bytecode) &&
                             is_pair(res) && car(res) == SCM::from_fixnum(2) &&
                             !bc_check_macro_is_memoized(as_obj<BytecodeObj>(cl->bytecode), 999999u);
                    // Verify map compiles via standard OP_GLOBAL_REF + OP_TAIL_CALL (no HOF inlining!)
                    if (ops_ok) {
                        auto* bc = as_obj<BytecodeObj>(cl->bytecode);
                        bool saw_global_ref = false;
                        for (uint32_t insn : bc->code) {
                            uint8_t op = dec_op(insn);
                            if (op == OP_GLOBAL_REF) saw_global_ref = true;
                            if (op >= OP_NUM_OPS || op_name(op) == nullptr) ops_ok = false;
                        }
                        ops_ok = ops_ok && saw_global_ref;
                    }
                }
                // Verify kOpMeta consistency across all opcodes in bytecode_ops.def
                bool meta_ok = true;
                for (uint8_t op = 0; op < OP_NUM_OPS; ++op) {
                    if (!kOpMeta[op].name || !kOpMeta[op].name[0]) {
                        meta_ok = false;
                    }
                    if (op_uses_arith_guard(op) != (op_guard_kind(op) == GuardKind::Arith)) meta_ok = false;
                    if (op_uses_core_guard(op) != (op_guard_kind(op) == GuardKind::Core)) meta_ok = false;
                }
                // struct-ref, hashq, string-hash must NOT be marked jit_leaf_no_gc=true
                auto leaf_allows_gc = [&](const char* name) {
                    SCM var = v.lookup(name);
                    return is_variable(var) && is_subr(as_obj<VariableObj>(var)->value) &&
                           !as_obj<SubrObj>(as_obj<VariableObj>(var)->value)->jit_leaf_no_gc;
                };
                bool leaves_ok = leaf_allows_gc("struct-ref") &&
                                 leaf_allows_gc("hashq") &&
                                 leaf_allows_gc("string-hash");
                check_arch("Single-Source-of-Truth bytecode_ops.def, standard HOF calls & leaf no_gc audit",
                           ops_ok && meta_ok && leaves_ok);
            }

            // 47. Round-3 Hardening: ContinuationObj::set_stack_snap shrink/uncharge & deferred SMOB finalizers
            {
                HandleScope hs(v.heap());
                Handle h_k = hs.create(v.heap().alloc_scm<ContinuationObj>(SCM_BOOL_F));
                auto* ko = as_obj<ContinuationObj>(h_k.get());
                std::vector<SCM> big(512, SCM::from_fixnum(7));
                std::vector<SCM> small(4, SCM::from_fixnum(9));
                ko->set_stack_snap(v.heap(), big.data(), big.size());
                bool grew_ok = (ko->snap_stack_size() == 512 &&
                                ko->snap_capacity_bytes() >= 512 * sizeof(SCM));
                ko->set_stack_snap(v.heap(), small.data(), small.size());
                bool shrank_ok = (ko->snap_stack_size() == 4 &&
                                  ko->snap_capacity_bytes() == 0 &&
                                  ko->snap_stack_data()[3] == SCM::from_fixnum(9));

                // Verify SMOB finalization under real JIT allocation churn completes safely without UAF
                // (during JIT bump-refill, PortObj finalizers run synchronously while SMOB free_fn is deferred
                // until after_gc_async / non-JIT GC).
                static int r3_smob_freed = 0;
                r3_smob_freed = 0;
                SmobTypeInfo sinfo;
                sinfo.name = "r3-deferred-smob";
                sinfo.free_fn = [](SCM) { ++r3_smob_freed; };
                size_t st = v.make_smob_type(sinfo);
                auto drop_smobs = [&]() __attribute__((noinline)) {
                    for (int i = 0; i < 8; ++i) {
                        volatile SCM s = v.heap().alloc_scm<SmobObj>(st);
                        (void)s;
                    }
                };
                drop_smobs();
                volatile uint64_t scrub[64];
                for (int i = 0; i < 64; ++i) scrub[i] = 0;
                (void)scrub[0];
                // Run a hot JIT loop that triggers bump-refill GC while unreachable SMOBs exist
                SCM jit_res = v.eval_string(
                    "(let ((churn (lambda (n) "
                    "                (let lp ((i 0) (acc '())) "
                    "                  (if (= i n) (car acc) (lp (+ i 1) (cons i '()))))))) "
                    "  (do ((k 0 (+ k 1))) ((= k 35)) (churn 200)) "
                    "  (churn 150000))");
                v.heap().collect();
                v.heap().run_pending_finalizers(true);
                bool jit_smob_ok = jit_res.is_fixnum() && jit_res.to_fixnum() == 149999 &&
                                   r3_smob_freed >= 1 && !v.heap().has_pending_finalizers();
                check_arch("Round-3 Hardening: ContinuationObj::set_stack_snap shrink & JIT deferred SMOB finalizers",
                           grew_ok && shrank_ok && jit_smob_ok);
            }
        }
    }

    std::cout << "C++ Tests: " << g_pass << " passed, " << g_fail << " failed.\n";
    return g_fail == 0 ? 0 : 1;
}
