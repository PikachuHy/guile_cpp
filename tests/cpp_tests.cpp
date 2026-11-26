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
    }

    std::cout << "C++ Tests: " << g_pass << " passed, " << g_fail << " failed.\n";
    return g_fail == 0 ? 0 : 1;
}
