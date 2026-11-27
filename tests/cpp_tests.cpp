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
                  (define a (f 10))
                  (define b (f 10))
                  (define old-f f)
                  (set! f (lambda (n) (* n 100)))
                  (define c (old-f 5))
                  (list a b c)))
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

    std::cout << "C++ Tests: " << g_pass << " passed, " << g_fail << " failed.\n";
    return g_fail == 0 ? 0 : 1;
}
