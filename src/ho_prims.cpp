// guile_cpp -- a C++20 reimplementation of GNU Guile 1.8.8.
//
// Copyright (C) 2026 PikachuHy
//
// This library is free software; you can redistribute it and/or modify it
// under the terms of the GNU Lesser General Public License as published by
// the Free Software Foundation; either version 2.1 of the License, or (at
// your option) any later version.
//
// This library is distributed in the hope that it will be useful, but
// WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
// General Public License for more details.
//
// You should have received a copy of the GNU Lesser General Public License
// along with this library; if not, write to the Free Software Foundation,
// Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301 USA

// Call/cc-reentrant Scheme-hosted higher-order primitives (core + SRFI-1/13/14).

#include "guile_cpp/vm.hpp"

namespace guile {

void VM::init_ho_scheme_prims() {
    // Install pure call/cc-reentrant Scheme implementations of higher-order core & SRFI-13
    // primitives directly into (guile) (the-root-module), eliminating C-stack callback loops
    // and StringBuf callback pinning hazards uniformly across Bytecode VM and ARM64 JIT.
    static const char* HO_CORE_SCHEME = R"SCM(
(eval
 '(let ((%car car) (%cdr cdr) (%cons cons) (%null? null?) (%pair? pair?)
        (%eq? eq?) (%list? list?) (%procedure? procedure?) (%char? char?)
        (%char-set? char-set?) (%char=? char=?) (%char-set-contains? char-set-contains?)
        (%string? string?) (%string-ref string-ref) (%string-set! string-set!)
        (%string-copy string-copy) (%string-append string-append) (%substring substring)
        (%reverse reverse) (%list->string list->string)
        (%reverse-list->string reverse-list->string)
        (%apply apply) (%set-cdr! set-cdr!)
        (%integer? integer?) (%exact? exact?)
        (%+ +) (%- -) (%< <) (%> >) (%>= >=) (%= =)
        (%scm-error scm-error)
        (%cs-ws (%default-whitespace-charset)) (%cs-gr (%default-graphic-charset))
        (%parse-bounds %srfi13-parse-bounds) (%chk-mut %srfi13-check-mutable)
        (%wta %srfi13-wrong-type-arg) (%oor %srfi13-out-of-range)
        (%req1 %srfi13-require-1arg-proc)
        (%cmp-res %srfi13-compare-result)
        (%str-cnt-fast %string-count-fast)
        (%hook-prep %hook-prepare-run)
        (%env-alist %environment-bindings-alist))

    (define (%check-pred pred subr pos)
      (cond ((%char? pred) #t)
            ((%char-set? pred) #t)
            ((%procedure? pred) (%req1 pred subr pos))
            (else (%wta subr pos pred "char, char-set, or procedure"))))

    (define (%match pred c)
      (cond ((%char? pred) (%char=? c pred))
            ((%char-set? pred) (%char-set-contains? pred c))
            (else (pred c))))

    (define (string-any-c-code pred s . rest)
      (let* ((b (%parse-bounds s rest "string-any" 2 3))
             (start (%car b))
             (end (%cdr b)))
        (%check-pred pred "string-any" 1)
        (if (%procedure? pred)
            (let lp ((i start))
              (if (%>= i end)
                  #f
                  (let ((r (pred (%string-ref s i))))
                    (if r r (lp (%+ i 1))))))
            (let lp ((i start))
              (cond ((%>= i end) #f)
                    ((%match pred (%string-ref s i)) #t)
                    (else (lp (%+ i 1))))))))

    (define (string-every-c-code pred s . rest)
      (let* ((b (%parse-bounds s rest "string-every" 2 3))
             (start (%car b))
             (end (%cdr b)))
        (%check-pred pred "string-every" 1)
        (if (%procedure? pred)
            (let lp ((i start) (last #t))
              (if (%>= i end)
                  last
                  (let ((r (pred (%string-ref s i))))
                    (if r (lp (%+ i 1) r) #f))))
            (let lp ((i start))
              (cond ((%>= i end) #t)
                    ((not (%match pred (%string-ref s i))) #f)
                    (else (lp (%+ i 1))))))))

    (define (string-tabulate proc len)
      (%req1 proc "string-tabulate" 1)
      (if (or (not (%integer? len)) (not (%exact? len)))
          (%wta "string-tabulate" 2 len "exact integer"))
      (if (or (%< len 0) (%> len 268435456)) (%oor "string-tabulate" len))
      (let lp ((i 0) (chars '()))
        (if (%>= i len)
            (%reverse-list->string chars)
            (let ((c (proc i)))
              (if (not (%char? c)) (%scm-error 'misc-error "string-tabulate" "procedure returned non-char: ~S" (%cons c '()) #f))
              (lp (%+ i 1) (%cons c chars))))))

    (define (%trim-impl s rest left? right? subr)
      (let* ((has-pred (%pair? rest))
             (pred (if has-pred (%car rest) %cs-ws))
             (bounds-rest (if has-pred (%cdr rest) '()))
             (b (%parse-bounds s bounds-rest subr 1 3))
             (start (%car b))
             (end (%cdr b)))
        (%check-pred pred subr 2)
        (let ((i (if left?
                     (let lp ((k start))
                       (if (and (%< k end) (%match pred (%string-ref s k)))
                           (lp (%+ k 1))
                           k))
                     start)))
          (let ((j (if right?
                       (let lp ((k end))
                         (if (and (%> k i) (%match pred (%string-ref s (%- k 1))))
                             (lp (%- k 1))
                             k))
                       end)))
            (%substring s i j)))))

    (define (string-trim s . rest) (%trim-impl s rest #t #f "string-trim"))
    (define (string-trim-right s . rest) (%trim-impl s rest #f #t "string-trim-right"))
    (define (string-trim-both s . rest) (%trim-impl s rest #t #t "string-trim-both"))

    (define (string-index s pred . rest)
      (let* ((b (%parse-bounds s rest "string-index" 1 3))
             (start (%car b))
             (end (%cdr b)))
        (%check-pred pred "string-index" 2)
        (let lp ((i start))
          (cond ((%>= i end) #f)
                ((%match pred (%string-ref s i)) i)
                (else (lp (%+ i 1)))))))

    (define (string-rindex s pred . rest)
      (let* ((b (%parse-bounds s rest "string-rindex" 1 3))
             (start (%car b))
             (end (%cdr b)))
        (%check-pred pred "string-rindex" 2)
        (let lp ((i (%- end 1)))
          (cond ((%< i start) #f)
                ((%match pred (%string-ref s i)) i)
                (else (lp (%- i 1)))))))

    (define (string-index-right s pred . rest)
      (let* ((b (%parse-bounds s rest "string-index-right" 1 3))
             (start (%car b))
             (end (%cdr b)))
        (%check-pred pred "string-index-right" 2)
        (let lp ((i (%- end 1)))
          (cond ((%< i start) #f)
                ((%match pred (%string-ref s i)) i)
                (else (lp (%- i 1)))))))

    (define (string-skip s pred . rest)
      (let* ((b (%parse-bounds s rest "string-skip" 1 3))
             (start (%car b))
             (end (%cdr b)))
        (%check-pred pred "string-skip" 2)
        (let lp ((i start))
          (cond ((%>= i end) #f)
                ((not (%match pred (%string-ref s i))) i)
                (else (lp (%+ i 1)))))))

    (define (string-skip-right s pred . rest)
      (let* ((b (%parse-bounds s rest "string-skip-right" 1 3))
             (start (%car b))
             (end (%cdr b)))
        (%check-pred pred "string-skip-right" 2)
        (let lp ((i (%- end 1)))
          (cond ((%< i start) #f)
                ((not (%match pred (%string-ref s i))) i)
                (else (lp (%- i 1)))))))

    (define (string-compare s1 s2 proc< proc= proc> . rest)
      (if (not (%procedure? proc<)) (%wta "string-compare" 3 proc< "procedure"))
      (if (not (%procedure? proc=)) (%wta "string-compare" 4 proc= "procedure"))
      (if (not (%procedure? proc>)) (%wta "string-compare" 5 proc> "procedure"))
      (let* ((r (%cmp-res s1 s2 rest #f))
             (tag (%car r))
             (idx (%cdr r)))
        (cond ((%< tag 0) (proc< idx))
              ((%> tag 0) (proc> idx))
              (else (proc= idx)))))

    (define (string-compare-ci s1 s2 proc< proc= proc> . rest)
      (if (not (%procedure? proc<)) (%wta "string-compare-ci" 3 proc< "procedure"))
      (if (not (%procedure? proc=)) (%wta "string-compare-ci" 4 proc= "procedure"))
      (if (not (%procedure? proc>)) (%wta "string-compare-ci" 5 proc> "procedure"))
      (let* ((r (%cmp-res s1 s2 rest #t))
             (tag (%car r))
             (idx (%cdr r)))
        (cond ((%< tag 0) (proc< idx))
              ((%> tag 0) (proc> idx))
              (else (proc= idx)))))

    (define (string-map proc s . rest)
      (%req1 proc "string-map" 1)
      (let* ((b (%parse-bounds s rest "string-map" 2 3))
             (start (%car b))
             (end (%cdr b)))
        (let lp ((i start) (chars '()))
          (if (%>= i end)
              (%reverse-list->string chars)
              (let ((c (proc (%string-ref s i))))
                (if (not (%char? c)) (%scm-error 'misc-error "string-map" "procedure returned non-char: ~S" (%cons c '()) #f))
                (lp (%+ i 1) (%cons c chars)))))))

    (define (string-map! proc s . rest)
      (%req1 proc "string-map!" 1)
      (let* ((b (%parse-bounds s rest "string-map!" 2 3))
             (start (%car b))
             (end (%cdr b)))
        (%chk-mut s "string-map!" 2)
        (let lp ((i start))
          (if (%< i end)
              (let ((c (proc (%string-ref s i))))
                (if (not (%char? c)) (%scm-error 'misc-error "string-map!" "procedure returned non-char: ~S" (%cons c '()) #f))
                (%string-set! s i c)
                (lp (%+ i 1)))))))

    (define (string-fold kons knil s . rest)
      (if (not (%procedure? kons)) (%wta "string-fold" 1 kons "procedure"))
      (let* ((b (%parse-bounds s rest "string-fold" 3 4))
             (start (%car b))
             (end (%cdr b)))
        (let lp ((i start) (acc knil))
          (if (%>= i end)
              acc
              (lp (%+ i 1) (kons (%string-ref s i) acc))))))

    (define (string-fold-right kons knil s . rest)
      (if (not (%procedure? kons)) (%wta "string-fold-right" 1 kons "procedure"))
      (let* ((b (%parse-bounds s rest "string-fold-right" 3 4))
             (start (%car b))
             (end (%cdr b)))
        (let lp ((i (%- end 1)) (acc knil))
          (if (%< i start)
              acc
              (lp (%- i 1) (kons (%string-ref s i) acc))))))

    (define (string-for-each proc s . rest)
      (%req1 proc "string-for-each" 1)
      (let* ((b (%parse-bounds s rest "string-for-each" 2 3))
             (start (%car b))
             (end (%cdr b)))
        (let lp ((i start))
          (if (%< i end)
              (begin
                (proc (%string-ref s i))
                (lp (%+ i 1)))))))

    (define (string-for-each-index proc s . rest)
      (%req1 proc "string-for-each-index" 1)
      (let* ((b (%parse-bounds s rest "string-for-each-index" 2 3))
             (start (%car b))
             (end (%cdr b)))
        (let lp ((i start))
          (if (%< i end)
              (begin
                (proc i)
                (lp (%+ i 1)))))))

    (define (string-filter s pred . rest)
      (let* ((b (%parse-bounds s rest "string-filter" 1 3))
             (start (%car b))
             (end (%cdr b)))
        (%check-pred pred "string-filter" 2)
        (let lp ((i start) (chars '()))
          (if (%>= i end)
              (%reverse-list->string chars)
              (let ((c (%string-ref s i)))
                (lp (%+ i 1) (if (%match pred c) (%cons c chars) chars)))))))

    (define (string-delete s pred . rest)
      (let* ((b (%parse-bounds s rest "string-delete" 1 3))
             (start (%car b))
             (end (%cdr b)))
        (%check-pred pred "string-delete" 2)
        (let lp ((i start) (chars '()))
          (if (%>= i end)
              (%reverse-list->string chars)
              (let ((c (%string-ref s i)))
                (lp (%+ i 1) (if (%match pred c) chars (%cons c chars))))))))

    (define (string-tokenize s . rest)
      (let* ((has-cs (%pair? rest))
             (cs (if has-cs (%car rest) %cs-gr))
             (bounds-rest (if has-cs (%cdr rest) '()))
             (b (%parse-bounds s bounds-rest "string-tokenize" 1 3))
             (start (%car b))
             (end (%cdr b)))
        (if (not (%char-set? cs)) (%wta "string-tokenize" 2 cs "char-set"))
        (let lp ((i start) (acc '()))
          (let skip ((k i))
            (if (and (%< k end) (not (%match cs (%string-ref s k))))
                (skip (%+ k 1))
                (if (%>= k end)
                    (%reverse acc)
                    (let take ((j k))
                      (if (and (%< j end) (%match cs (%string-ref s j)))
                          (take (%+ j 1))
                          (lp j (%cons (%substring s k j) acc))))))))))

    (define (string-unfold p f g seed . rest)
      (if (and (%pair? rest) (%pair? (%cdr rest)) (not (%null? (%cdr (%cdr rest)))))
          (%scm-error 'wrong-number-of-args #f "Wrong number of arguments to ~A" (%cons string-unfold '()) #f))
      (if (not (%procedure? p)) (%wta "string-unfold" 1 p "procedure"))
      (if (not (%procedure? f)) (%wta "string-unfold" 2 f "procedure"))
      (if (not (%procedure? g)) (%wta "string-unfold" 3 g "procedure"))
      (let* ((has-base (%pair? rest))
             (base (if has-base (%car rest) ""))
             (has-mf (and has-base (%pair? (%cdr rest))))
             (make-final (if has-mf (%car (%cdr rest)) #f)))
        (if (not (%string? base)) (%wta "string-unfold" 5 base "string"))
        (if (and has-mf (not (%procedure? make-final)))
            (%wta "string-unfold" 6 make-final "procedure"))
        (if (p seed)
            (if has-mf
                (let ((tail (make-final seed)))
                  (if (not (%string? tail)) (%wta "string-unfold" 6 tail "string"))
                  (%string-append base tail))
                base)
            (let ((c0 (f seed)))
              (if (not (%char? c0)) (%scm-error 'misc-error "string-unfold" "procedure returned non-char: ~S" (%cons c0 '()) #f))
              (let ((base-snap (%string-copy base)))
                (let lp ((sd (g seed)) (chars (%cons c0 '())))
                  (if (p sd)
                      (let ((mid (%reverse-list->string chars)))
                        (if has-mf
                            (let ((tail (make-final sd)))
                              (if (not (%string? tail)) (%wta "string-unfold" 6 tail "string"))
                              (%string-append base-snap mid tail))
                            (%string-append base-snap mid)))
                      (let ((c (f sd)))
                        (if (not (%char? c)) (%scm-error 'misc-error "string-unfold" "procedure returned non-char: ~S" (%cons c '()) #f))
                        (lp (g sd) (%cons c chars))))))))))

    (define (string-unfold-right p f g seed . rest)
      (if (and (%pair? rest) (%pair? (%cdr rest)) (not (%null? (%cdr (%cdr rest)))))
          (%scm-error 'wrong-number-of-args #f "Wrong number of arguments to ~A" (%cons string-unfold-right '()) #f))
      (if (not (%procedure? p)) (%wta "string-unfold-right" 1 p "procedure"))
      (if (not (%procedure? f)) (%wta "string-unfold-right" 2 f "procedure"))
      (if (not (%procedure? g)) (%wta "string-unfold-right" 3 g "procedure"))
      (let* ((has-base (%pair? rest))
             (base (if has-base (%car rest) ""))
             (has-mf (and has-base (%pair? (%cdr rest))))
             (make-final (if has-mf (%car (%cdr rest)) #f)))
        (if (not (%string? base)) (%wta "string-unfold-right" 5 base "string"))
        (if (and has-mf (not (%procedure? make-final)))
            (%wta "string-unfold-right" 6 make-final "procedure"))
        (if (p seed)
            (if has-mf
                (let ((head (make-final seed)))
                  (if (not (%string? head)) (%wta "string-unfold-right" 6 head "string"))
                  (%string-append head base))
                base)
            (let ((c0 (f seed)))
              (if (not (%char? c0)) (%scm-error 'misc-error "string-unfold-right" "procedure returned non-char: ~S" (%cons c0 '()) #f))
              (let ((base-snap (%string-copy base)))
                (let lp ((sd (g seed)) (chars (%cons c0 '())))
                  (if (p sd)
                      (let ((mid (%list->string chars)))
                        (if has-mf
                            (let ((head (make-final sd)))
                              (if (not (%string? head)) (%wta "string-unfold-right" 6 head "string"))
                              (%string-append head mid base-snap))
                            (%string-append mid base-snap)))
                      (let ((c (f sd)))
                        (if (not (%char? c)) (%scm-error 'misc-error "string-unfold-right" "procedure returned non-char: ~S" (%cons c '()) #f))
                        (lp (g sd) (%cons c chars))))))))))

    (define (string-count s pred . rest)
      (let ((r (%str-cnt-fast s pred rest)))
        (if (%pair? r)
            (let ((start (%car r)) (end (%cdr r)))
              (let lp ((i start) (cnt 0))
                (if (%>= i end)
                    cnt
                    (lp (%+ i 1) (if (pred (%string-ref s i)) (%+ cnt 1) cnt)))))
            r)))

    (define (run-hook hook . args)
      (let ((procs (%hook-prep hook args)))
        (let lp ((ps procs))
          (if (%pair? ps)
              (begin
                (%apply (%car ps) args)
                (lp (%cdr ps)))))))

    (define (environment-fold env proc init)
      (if (not (%procedure? proc)) (%wta "environment-fold" 2 proc "procedure"))
      (let lp ((xs (%env-alist env)) (acc init))
        (if (%null? xs)
            acc
            (let ((entry (%car xs)))
              (lp (%cdr xs) (proc (%car entry) (%cdr entry) acc))))))

    (define (and-map f lst)
      (if (not (%procedure? f)) (%wta "and-map" 1 f "procedure"))
      (if (%null? lst)
          #t
          (let lp ((l lst) (tort lst) (power 1) (lam 0))
            (if (%pair? l)
                (let ((elt (%car l)) (nxt (%cdr l)))
                  (if (%null? nxt)
                      (f elt)
                      (let ((r (f elt)))
                        (if r
                            (let ((nlam (%+ lam 1)))
                              (if (%eq? nlam power)
                                  (lp nxt nxt (%+ power power) 0)
                                  (if (%eq? nxt tort)
                                      (%wta "and-map" 2 lst "proper list")
                                      (lp nxt tort power nlam))))
                            #f))))
                (%wta "and-map" 2 lst "proper list")))))

    (define (or-map f lst)
      (if (not (%procedure? f)) (%wta "or-map" 1 f "procedure"))
      (let lp ((l lst) (tort lst) (power 1) (lam 0))
        (cond ((%null? l) #f)
              ((%pair? l)
               (let ((elt (%car l)) (nxt (%cdr l)))
                 (if (%null? nxt)
                     (f elt)
                     (let ((r (f elt)))
                       (if r
                           r
                           (let ((nlam (%+ lam 1)))
                             (if (%eq? nlam power)
                                 (lp nxt nxt (%+ power power) 0)
                                 (if (%eq? nxt tort)
                                     (%wta "or-map" 2 lst "proper list")
                                     (lp nxt tort power nlam)))))))))
              (else (%wta "or-map" 2 lst "proper list")))))

    (let install ((ps (list
      (%cons 'and-map and-map)
      (%cons 'or-map or-map)
      (%cons 'string-any-c-code string-any-c-code)
      (%cons 'string-every-c-code string-every-c-code)
      (%cons 'string-tabulate string-tabulate)
      (%cons 'string-trim string-trim)
      (%cons 'string-trim-right string-trim-right)
      (%cons 'string-trim-both string-trim-both)
      (%cons 'string-index string-index)
      (%cons 'string-rindex string-rindex)
      (%cons 'string-index-right string-index-right)
      (%cons 'string-skip string-skip)
      (%cons 'string-skip-right string-skip-right)
      (%cons 'string-compare string-compare)
      (%cons 'string-compare-ci string-compare-ci)
      (%cons 'string-count string-count)
      (%cons 'string-map string-map)
      (%cons 'string-map! string-map!)
      (%cons 'string-fold string-fold)
      (%cons 'string-fold-right string-fold-right)
      (%cons 'string-for-each string-for-each)
      (%cons 'string-for-each-index string-for-each-index)
      (%cons 'string-filter string-filter)
      (%cons 'string-delete string-delete)
      (%cons 'string-tokenize string-tokenize)
      (%cons 'string-unfold string-unfold)
      (%cons 'string-unfold-right string-unfold-right)
      (%cons 'run-hook run-hook)
      (%cons 'environment-fold environment-fold))))
      (if (%pair? ps)
          (let ((p (%car ps)))
            (module-define! the-root-module (%car p) (%cdr p))
            (install (%cdr ps))))))
 the-root-module)
)SCM";
    eval_string(HO_CORE_SCHEME);
}

void VM::init_core_ho_scheme_prims() {
    // Installed BEFORE boot-9.scm directly into pre_modules_obarray (and copied to
    // (guile) by post_boot_init_modules). Pure, lexically-isolated, call/cc-reentrant
    // Scheme implementations replacing legacy C++ SpecialSubrs!
    static const char* CORE_BOOT_HO_SCHEME = R"SCM(
(let ((%car car) (%cdr cdr) (%cons cons) (%set-cdr! set-cdr!) (%null? null?) (%pair? pair?)
      (%eq? eq?) (%procedure? procedure?) (%string? string?) (%char? char?) (%char-set? char-set?)
      (%integer->char integer->char) (%reverse reverse)
      (%string-length string-length) (%string-ref string-ref) (%string-copy string-copy) (%substring substring)
      (%str-split-fast %string-split-fast)
      (%apply apply) (%+ +) (%- -) (%= =) (%< <) (%<= <=) (%> >) (%quotient quotient)
      (%vector-ref vector-ref)
      (%open-in open-input-string) (%open-out open-output-string) (%get-out get-output-string)
      (%wta %srfi13-wrong-type-arg) (%oor %srfi13-out-of-range)
      (%req1 %srfi13-require-1arg-proc)
      (%map-val %map-validate-lists)
      (%val-list %validate-proper-list)
      (%active-ports %active-ports-list)
      (%cs-next %char-set-next)
      (%cs-new %char-set-new)
      (%cs-add! %char-set-add-char!)
      (%hash-snap %hash-snapshot-handles)
      (%sort-prep %sort-prepare)
      (%sort-prep-r %sort-prepare-restricted)
      (%sort-prep-m %sort-prepare-merge)
      (%sort-fin %sort-finish!)
      (%arr-prep %array-prepare-iter)
      (%arr-args %array-step-args)
      (%arr-wr %array-step-write!)
      (%read read)
      (%eof? eof-object?)
      (%prim-eval primitive-eval)
      (%dyn-wind dynamic-wind)
      (%cur-mod current-module)
      (%set-cur-mod set-current-module)
      (%mod? %module?)
      (%scm-error scm-error))

  (define (%step-lists lists subr)
    (let lp ((rem lists) (any-empty #f) (any-nonempty #f) (cars '()) (cdrs '()))
      (if (%null? rem)
          (if any-empty
              (begin
                (if any-nonempty (%oor subr lists))
                #f)
              (%cons (%reverse cars) (%reverse cdrs)))
          (let ((l (%car rem)))
            (cond ((%null? l)
                   (lp (%cdr rem) #t any-nonempty cars cdrs))
                  ((%pair? l)
                   (if any-empty
                       (lp (%cdr rem) #t #t cars cdrs)
                       (lp (%cdr rem) #f #t (%cons (%car l) cars) (%cons (%cdr l) cdrs))))
                  (else (%wta subr 2 l "list")))))))

  (define (%make-false-list ls)
    (let lp ((cur ls) (acc '()))
      (if (%null? cur) acc (lp (%cdr cur) (%cons #f acc)))))

  (define (%brent-update-cycs next-ls tls cycs)
    (let lp ((xs next-ls) (ys tls) (cs cycs) (all #t) (out '()))
      (if (%null? xs)
          (%cons (%reverse out) all)
          (let ((hit (or (%car cs) (%eq? (%car xs) (%car ys)))))
            (lp (%cdr xs) (%cdr ys) (%cdr cs) (and all hit) (%cons hit out))))))

  (define (%map-impl proc lst rest subr)
    (%map-val proc (%cons lst rest) #f subr)
    (if (%null? rest)
        (let lp ((cur lst) (tort lst) (power 1) (lam 0) (acc '()))
          (cond ((%null? cur) (%reverse acc))
                ((%pair? cur)
                 (let ((elt (%car cur)) (nxt (%cdr cur)) (nlam (%+ lam 1)))
                   (let ((nacc (%cons (proc elt) acc)))
                     (if (%eq? nlam power)
                         (lp nxt nxt (%+ power power) 0 nacc)
                         (if (%eq? nxt tort)
                             (%wta subr 2 cur "list")
                             (lp nxt tort power nlam nacc))))))
                (else (%wta subr 2 cur "list"))))
        (if (%null? (%cdr rest))
            (let ((b0 (%car rest)))
              (let lp ((a lst) (b b0) (ta lst) (tb b0) (ca #f) (cb #f) (power 1) (lam 0) (acc '()))
                (cond ((%null? a)
                       (cond ((%null? b) (%reverse acc))
                             ((%pair? b) (%oor subr (%cons a (%cons b '()))))
                             (else (%wta subr 2 b "list"))))
                      ((%pair? a)
                       (cond ((%null? b) (%oor subr (%cons a (%cons b '()))))
                             ((%pair? b)
                              (let ((ea (%car a)) (na (%cdr a)) (eb (%car b)) (nb (%cdr b)) (nlam (%+ lam 1)))
                                (let ((nacc (%cons (proc ea eb) acc)))
                                  (if (%eq? nlam power)
                                      (lp na nb na nb #f #f (%+ power power) 0 nacc)
                                      (let ((nca (or ca (%eq? na ta))) (ncb (or cb (%eq? nb tb))))
                                        (if (and nca ncb)
                                            (%wta subr 2 a "list")
                                            (lp na nb ta tb nca ncb power nlam nacc)))))))
                             (else (%wta subr 2 b "list"))))
                      (else (%wta subr 2 a "list")))))
            (let* ((init-ls (%cons lst rest))
                   (init-cycs (%make-false-list init-ls)))
              (let lp ((ls init-ls) (tls init-ls) (cycs init-cycs) (power 1) (lam 0) (acc '()))
                (let ((step (%step-lists ls subr)))
                  (if step
                      (let ((r (%apply proc (%car step)))
                            (next-ls (%cdr step))
                            (nlam (%+ lam 1)))
                        (let ((nacc (%cons r acc)))
                          (if (%eq? nlam power)
                              (lp next-ls next-ls init-cycs (%+ power power) 0 nacc)
                              (let ((u (%brent-update-cycs next-ls tls cycs)))
                                (if (%cdr u)
                                    (%wta subr 2 (%car ls) "list")
                                    (lp next-ls tls (%car u) power nlam nacc))))))
                      (%reverse acc))))))))

  (define (map proc lst . rest)
    (%map-impl proc lst rest "map"))

  (define (map-in-order proc lst . rest)
    (%map-impl proc lst rest "map-in-order"))

  (define (for-each proc lst . rest)
    (%map-val proc (%cons lst rest) #f "for-each")
    (if (%null? rest)
        (let lp ((cur lst) (tort lst) (power 1) (lam 0))
          (cond ((%null? cur) (if #f #f))
                ((%pair? cur)
                 (let ((elt (%car cur)) (nxt (%cdr cur)) (nlam (%+ lam 1)))
                   (proc elt)
                   (if (%eq? nlam power)
                       (lp nxt nxt (%+ power power) 0)
                       (if (%eq? nxt tort)
                           (%wta "for-each" 2 cur "list")
                           (lp nxt tort power nlam)))))
                (else (%wta "for-each" 2 cur "list"))))
        (if (%null? (%cdr rest))
            (let ((b0 (%car rest)))
              (let lp ((a lst) (b b0) (ta lst) (tb b0) (ca #f) (cb #f) (power 1) (lam 0))
                (cond ((%null? a)
                       (cond ((%null? b) (if #f #f))
                             ((%pair? b) (%oor "for-each" (%cons a (%cons b '()))))
                             (else (%wta "for-each" 2 b "list"))))
                      ((%pair? a)
                       (cond ((%null? b) (%oor "for-each" (%cons a (%cons b '()))))
                             ((%pair? b)
                              (let ((ea (%car a)) (na (%cdr a)) (eb (%car b)) (nb (%cdr b)) (nlam (%+ lam 1)))
                                (proc ea eb)
                                (if (%eq? nlam power)
                                    (lp na nb na nb #f #f (%+ power power) 0)
                                    (let ((nca (or ca (%eq? na ta))) (ncb (or cb (%eq? nb tb))))
                                      (if (and nca ncb)
                                          (%wta "for-each" 2 a "list")
                                          (lp na nb ta tb nca ncb power nlam))))))
                             (else (%wta "for-each" 2 b "list"))))
                      (else (%wta "for-each" 2 a "list")))))
            (let* ((init-ls (%cons lst rest))
                   (init-cycs (%make-false-list init-ls)))
              (let lp ((ls init-ls) (tls init-ls) (cycs init-cycs) (power 1) (lam 0))
                (let ((step (%step-lists ls "for-each")))
                  (if step
                      (let ((next-ls (%cdr step)) (nlam (%+ lam 1)))
                        (%apply proc (%car step))
                        (if (%eq? nlam power)
                            (lp next-ls next-ls init-cycs (%+ power power) 0)
                            (let ((u (%brent-update-cycs next-ls tls cycs)))
                              (if (%cdr u)
                                  (%wta "for-each" 2 (%car ls) "list")
                                  (lp next-ls tls (%car u) power nlam)))))
                      (if #f #f))))))))

  (define (call-with-input-string str proc)
    (if (not (%string? str)) (%wta "call-with-input-string" 1 str "string"))
    (if (not (%procedure? proc)) (%wta "call-with-input-string" 2 proc "procedure"))
    (proc (%open-in str)))

  (define (call-with-output-string proc)
    (if (not (%procedure? proc)) (%wta "call-with-output-string" 1 proc "procedure"))
    (let ((p (%open-out)))
      (proc p)
      (%get-out p)))

  (define (hash-for-each proc tbl)
    (let lp ((xs (%hash-snap proc tbl "hash-for-each" #f)))
      (if (%pair? xs)
          (let ((e (%car xs)))
            (proc (%car e) (%cdr e))
            (lp (%cdr xs)))
          (if #f #f))))

  (define (hash-fold proc init tbl)
    (let lp ((xs (%hash-snap proc tbl "hash-fold" #f)) (acc init))
      (if (%pair? xs)
          (let ((e (%car xs)))
            (lp (%cdr xs) (proc (%car e) (%cdr e) acc)))
          acc)))

  (define (hash-for-each-handle proc tbl)
    (let lp ((xs (%hash-snap proc tbl "hash-for-each-handle" #t)))
      (if (%pair? xs)
          (begin
            (proc (%car xs))
            (lp (%cdr xs)))
          (if #f #f))))

  (define (hash-map->list proc tbl)
    (let lp ((xs (%hash-snap proc tbl "hash-map->list" #f)) (acc '()))
      (if (%pair? xs)
          (let ((e (%car xs)))
            (lp (%cdr xs) (%cons (proc (%car e) (%cdr e)) acc)))
          acc)))

  (define (hash-count pred tbl)
    (let lp ((xs (%hash-snap pred tbl "hash-count" #f)) (cnt 0))
      (if (%pair? xs)
          (let ((e (%car xs)))
            (lp (%cdr xs) (if (pred (%car e) (%cdr e)) (%+ cnt 1) cnt)))
          cnt)))

  (define (%merge-lists left right less cell?)
    (let lp ((l left) (r right) (rev '()))
      (cond ((%null? l)
             (let drain ((a rev) (res r))
               (if (%null? a) res (drain (%cdr a) (%cons (%car a) res)))))
            ((%null? r)
             (let drain ((a rev) (res l))
               (if (%null? a) res (drain (%cdr a) (%cons (%car a) res)))))
            (else
             (let* ((le (%car l))
                    (re (%car r))
                    (lv (if cell? (%car le) le))
                    (rv (if cell? (%car re) re)))
               (if (less rv lv)
                   (lp l (%cdr r) (%cons re rev))
                   (lp (%cdr l) r (%cons le rev))))))))

  (define (%mergesort items len less cell?)
    (if (%<= len 1)
        items
        (let ((mid (%quotient len 2)))
          (let split ((i 0) (cur items) (rev-l '()))
            (if (%< i mid)
                (split (%+ i 1) (%cdr cur) (%cons (%car cur) rev-l))
                (let* ((left (%mergesort (%reverse rev-l) mid less cell?))
                       (right (%mergesort cur (%- len mid) less cell?)))
                  (%merge-lists left right less cell?)))))))

  (define (sort seq less)
    (let ((info (%sort-prep seq less #f #f "sort")))
      (if info
          (let* ((smode (%car info))
                 (len (%car (%cdr info)))
                 (cell? (%car (%cdr (%cdr info))))
                 (items (%cdr (%cdr (%cdr info)))))
            (%sort-fin seq smode 0 (%mergesort items len less cell?)))
          '())))

  (define (sort! seq less)
    (let ((info (%sort-prep seq less #t #f "sort!")))
      (if info
          (let* ((smode (%car info))
                 (len (%car (%cdr info)))
                 (cell? (%car (%cdr (%cdr info))))
                 (items (%cdr (%cdr (%cdr info)))))
            (%sort-fin seq smode 0 (%mergesort items len less cell?)))
          '())))

  (define (stable-sort seq less)
    (let ((info (%sort-prep seq less #f #f "stable-sort")))
      (if info
          (let* ((smode (%car info))
                 (len (%car (%cdr info)))
                 (cell? (%car (%cdr (%cdr info))))
                 (items (%cdr (%cdr (%cdr info)))))
            (%sort-fin seq smode 0 (%mergesort items len less cell?)))
          '())))

  (define (stable-sort! seq less)
    (let ((info (%sort-prep seq less #t #f "stable-sort!")))
      (if info
          (let* ((smode (%car info))
                 (len (%car (%cdr info)))
                 (cell? (%car (%cdr (%cdr info))))
                 (items (%cdr (%cdr (%cdr info)))))
            (%sort-fin seq smode 0 (%mergesort items len less cell?)))
          '())))

  (define (restricted-vector-sort! vec less start end)
    (let ((info (%sort-prep-r vec less start end)))
      (if info
          (%sort-fin vec 10 start (%mergesort (%cdr info) (%car info) less #f))
          (if #f #f))))

  (define (sorted? seq less)
    (let ((info (%sort-prep seq less #f #t "sorted?")))
      (if info
          (let ((items (%cdr (%cdr (%cdr info)))))
            (let lp ((cur items))
              (if (and (%pair? cur) (%pair? (%cdr cur)))
                  (if (less (%car (%cdr cur)) (%car cur))
                      #f
                      (lp (%cdr cur)))
                  #t)))
          #t)))

  (define (merge l1 l2 less)
    (let ((pair (%sort-prep-m l1 l2 less #f "merge")))
      (if pair
          (%merge-lists (%car pair) (%cdr pair) less #f)
          (if (%null? l1) l2 l1))))

  (define (merge! l1 l2 less)
    (let ((pair (%sort-prep-m l1 l2 less #t "merge!")))
      (if pair
          (%sort-fin l1 11 0 (%merge-lists (%car pair) (%cdr pair) less #t))
          (if (%null? l1) l2 l1))))

  (define (array-map! dst proc . srcs)
    (let ((meta (%arr-prep 0 "array-map!" proc (%cons dst srcs))))
      (if meta
          (let lp ((k 0))
            (let ((step (%arr-args meta k)))
              (if step
                  (let ((v (%apply proc (%cdr step))))
                    (%arr-wr meta (%car step) v)
                    (lp (%+ k 1)))
                  (if #f #f))))
          (if #f #f))))

  (define (array-for-each proc arr . srcs)
    (let ((meta (%arr-prep 1 "array-for-each" proc (%cons arr srcs))))
      (if meta
          (let lp ((k 0))
            (let ((step (%arr-args meta k)))
              (if step
                  (begin
                    (%apply proc (%cdr step))
                    (lp (%+ k 1)))
                  (if #f #f))))
          (if #f #f))))

  (define (array-index-map! dst proc)
    (let ((meta (%arr-prep 2 "array-index-map!" proc (%cons dst '()))))
      (if meta
          (let lp ((k 0))
            (let ((step (%arr-args meta k)))
              (if step
                  (let ((v (%apply proc (%cdr step))))
                    (%arr-wr meta (%car step) v)
                    (lp (%+ k 1)))
                  (if #f #f))))
          (if #f #f))))

  (define (filter pred lst)
    (%req1 pred "filter" 1)
    (%val-list "filter" 2 lst)
    (let lp ((cur lst) (slow lst) (step 0) (lim 1) (acc '()))
      (cond ((%null? cur) (%reverse acc))
            ((%pair? cur)
             (let* ((elt (%car cur)) (nxt (%cdr cur))
                    (res (pred elt))
                    (nstep (%+ step 1)))
               (if (and (%pair? nxt) (%eq? nxt slow)) (%wta "filter" 2 lst "proper list"))
               (if (%= nstep lim)
                   (lp nxt nxt 0 (%+ lim lim) (if res (%cons elt acc) acc))
                   (lp nxt slow nstep lim (if res (%cons elt acc) acc)))))
            (else (%wta "filter" 2 lst "proper list")))))

  (define (filter! pred lst)
    (%req1 pred "filter!" 1)
    (%val-list "filter!" 2 lst)
    (let lp ((cur lst) (slow lst) (step 0) (lim 1) (head '()) (prev '()))
      (cond ((%null? cur) head)
            ((%pair? cur)
             (let* ((nxt (%cdr cur))
                    (res (pred (%car cur)))
                    (nstep (%+ step 1)))
               (if (and (%pair? nxt) (%eq? nxt slow)) (%wta "filter!" 2 lst "proper list"))
               (let ((nslow (if (%= nstep lim) nxt slow))
                     (ns (if (%= nstep lim) 0 nstep))
                     (nl (if (%= nstep lim) (%+ lim lim) lim)))
                 (if res
                     (if (%null? head)
                         (lp nxt nslow ns nl cur cur)
                         (begin
                           (%set-cdr! prev cur)
                           (lp nxt nslow ns nl head cur)))
                     (begin
                       (if (not (%null? prev)) (%set-cdr! prev nxt))
                       (lp nxt nslow ns nl head prev))))))
            (else (%wta "filter!" 2 lst "proper list")))))

  (define (port-for-each proc)
    (if (not (%procedure? proc)) (%wta "port-for-each" 1 proc "procedure"))
    (let lp ((ps (%active-ports)))
      (if (%null? ps)
          (if #f #f)
          (begin
            (proc (%car ps))
            (lp (%cdr ps))))))

  (define (%cs-build base-cs chars)
    (let ((out (if base-cs (%cs-new base-cs) (%cs-new))))
      (let lp ((cur chars))
        (if (%null? cur)
            out
            (begin
              (%cs-add! out (%car cur))
              (lp (%cdr cur)))))))

  (define (char-set-count pred cs)
    (if (not (%procedure? pred)) (%wta "char-set-count" 1 pred "procedure"))
    (if (not (%char-set? cs)) (%wta "char-set-count" 2 cs "char-set"))
    (let lp ((i 0) (cnt 0))
      (let ((c (%cs-next cs i)))
        (if c
            (lp (%+ c 1) (if (pred (%integer->char c)) (%+ cnt 1) cnt))
            cnt))))

  (define (char-set-every pred cs)
    (if (not (%procedure? pred)) (%wta "char-set-every" 1 pred "procedure"))
    (if (not (%char-set? cs)) (%wta "char-set-every" 2 cs "char-set"))
    (let lp ((i 0) (last #t))
      (let ((c (%cs-next cs i)))
        (if c
            (let ((v (pred (%integer->char c))))
              (if v (lp (%+ c 1) v) #f))
            last))))

  (define (char-set-any pred cs)
    (if (not (%procedure? pred)) (%wta "char-set-any" 1 pred "procedure"))
    (if (not (%char-set? cs)) (%wta "char-set-any" 2 cs "char-set"))
    (let lp ((i 0))
      (let ((c (%cs-next cs i)))
        (if c
            (let ((v (pred (%integer->char c))))
              (if v v (lp (%+ c 1))))
            #f))))

  (define (char-set-fold kons knil cs)
    (if (not (%procedure? kons)) (%wta "char-set-fold" 1 kons "procedure"))
    (if (not (%char-set? cs)) (%wta "char-set-fold" 3 cs "char-set"))
    (let lp ((i 0) (acc knil))
      (let ((c (%cs-next cs i)))
        (if c
            (lp (%+ c 1) (kons (%integer->char c) acc))
            acc))))

  (define (char-set-for-each proc cs)
    (if (not (%procedure? proc)) (%wta "char-set-for-each" 1 proc "procedure"))
    (if (not (%char-set? cs)) (%wta "char-set-for-each" 2 cs "char-set"))
    (let lp ((i 0))
      (let ((c (%cs-next cs i)))
        (if c
            (begin
              (proc (%integer->char c))
              (lp (%+ c 1)))
            (if #f #f)))))

  (define (char-set-map proc cs)
    (if (not (%procedure? proc)) (%wta "char-set-map" 1 proc "procedure"))
    (if (not (%char-set? cs)) (%wta "char-set-map" 2 cs "char-set"))
    (let lp ((i 0) (acc '()))
      (let ((c (%cs-next cs i)))
        (if c
            (let ((r (proc (%integer->char c))))
              (if (not (%char? r)) (%scm-error 'misc-error "char-set-map" "procedure returned non-char: ~S" (%cons r '()) #f))
              (lp (%+ c 1) (%cons r acc)))
            (%cs-build #f acc)))))

  (define (char-set-filter pred cs . rest)
    (if (not (%procedure? pred)) (%wta "char-set-filter" 1 pred "procedure"))
    (if (not (%char-set? cs)) (%wta "char-set-filter" 2 cs "char-set"))
    (let ((base (if (%null? rest)
                    #f
                    (if (%null? (%cdr rest))
                        (let ((b (%car rest)))
                          (if (not (%char-set? b)) (%wta "char-set-filter" 3 b "char-set"))
                          b)
                        (%scm-error 'wrong-number-of-args "char-set-filter" "Wrong number of arguments to ~A" (%cons char-set-filter '()) #f)))))
      (let lp ((i 0) (acc '()))
        (let ((c (%cs-next cs i)))
          (if c
              (let ((ch (%integer->char c)))
                (lp (%+ c 1) (if (pred ch) (%cons ch acc) acc)))
              (%cs-build base acc))))))

  (define (char-set-filter! pred cs base)
    (if (not (%procedure? pred)) (%wta "char-set-filter!" 1 pred "procedure"))
    (if (not (%char-set? cs)) (%wta "char-set-filter!" 2 cs "char-set"))
    (if (not (%char-set? base)) (%wta "char-set-filter!" 3 base "char-set"))
    (let lp ((i 0))
      (let ((c (%cs-next cs i)))
        (if c
            (let ((ch (%integer->char c)))
              (if (pred ch) (%cs-add! base ch))
              (lp (%+ c 1)))
            base))))

  (define (char-set-unfold p f g seed . rest)
    (if (not (%procedure? p)) (%wta "char-set-unfold" 1 p "procedure"))
    (if (not (%procedure? f)) (%wta "char-set-unfold" 2 f "procedure"))
    (if (not (%procedure? g)) (%wta "char-set-unfold" 3 g "procedure"))
    (let ((base (if (%null? rest)
                    #f
                    (if (%null? (%cdr rest))
                        (let ((b (%car rest)))
                          (if (not (%char-set? b)) (%wta "char-set-unfold" 5 b "char-set"))
                          b)
                        (%scm-error 'wrong-number-of-args "char-set-unfold" "Wrong number of arguments to ~A" (%cons char-set-unfold '()) #f)))))
      (let lp ((s seed) (acc '()))
        (if (p s)
            (%cs-build base acc)
            (let ((ch (f s)))
              (if (not (%char? ch)) (%scm-error 'misc-error "char-set-unfold" "procedure returned non-char: ~S" (%cons ch '()) #f))
              (lp (g s) (%cons ch acc)))))))

  (define (char-set-unfold! p f g seed base)
    (if (not (%procedure? p)) (%wta "char-set-unfold!" 1 p "procedure"))
    (if (not (%procedure? f)) (%wta "char-set-unfold!" 2 f "procedure"))
    (if (not (%procedure? g)) (%wta "char-set-unfold!" 3 g "procedure"))
    (if (not (%char-set? base)) (%wta "char-set-unfold!" 5 base "char-set"))
    (let lp ((s seed))
      (if (p s)
          base
          (let ((ch (f s)))
            (if (not (%char? ch)) (%scm-error 'misc-error "char-set-unfold!" "procedure returned non-char: ~S" (%cons ch '()) #f))
            (%cs-add! base ch)
            (lp (g s))))))

  (define (eval-string str . rest)
    (if (and (%pair? rest) (not (%null? (%cdr rest))))
        (%scm-error 'wrong-number-of-args "eval-string" "Wrong number of arguments to ~A" (%cons eval-string '()) #f))
    (if (not (%string? str)) (%wta "eval-string" 1 str "string"))
    (let* ((mod-arg (if (%pair? rest) (%car rest) #f))
           (has-mod (if mod-arg #t #f)))
      (if (and has-mod (not (%mod? mod-arg)))
          (%wta "eval-string" 2 mod-arg "module"))
      (let ((run (lambda ()
                   (let ((port (%open-in str)))
                     (let lp ((res (if #f #f)))
                       (let ((form (%read port)))
                         (if (%eof? form)
                             res
                             (lp (%prim-eval form)))))))))
        (let ((mod (if has-mod mod-arg (%cur-mod))) (saved #f))
          (%dyn-wind
            (lambda ()
              (set! saved (%cur-mod))
              (if mod (%set-cur-mod mod)))
            run
            (lambda ()
              (set! mod (%cur-mod))
              (if saved (%set-cur-mod saved))))))))

  (define (string-split s pred)
    (let ((fast (%str-split-fast s pred)))
      (if fast
          fast
          (let* ((snap (%string-copy s))
                 (len (%string-length snap)))
            (let lp ((i 0) (start 0) (acc '()))
              (if (%< i len)
                  (if (pred (%string-ref snap i))
                      (lp (%+ i 1) (%+ i 1) (%cons (%substring snap start i) acc))
                      (lp (%+ i 1) start acc))
                  (%reverse (%cons (%substring snap start len) acc))))))))

  (%cons 'string-split
    (%cons string-split
      (%cons 'map
        (%cons map
          (%cons 'map-in-order
        (%cons map-in-order
          (%cons 'for-each
            (%cons for-each
              (%cons 'filter
                        (%cons filter
                          (%cons 'filter!
                            (%cons filter!
                              (%cons 'port-for-each
                                (%cons port-for-each
                                  (%cons 'char-set-count
                                    (%cons char-set-count
                                      (%cons 'char-set-every
                                        (%cons char-set-every
                                          (%cons 'char-set-any
                                            (%cons char-set-any
                                              (%cons 'char-set-fold
                                                (%cons char-set-fold
                                                  (%cons 'char-set-for-each
                                                    (%cons char-set-for-each
                                                      (%cons 'char-set-map
                                                        (%cons char-set-map
                                                          (%cons 'char-set-filter
                                                            (%cons char-set-filter
                                                              (%cons 'char-set-filter!
                                                                (%cons char-set-filter!
                                                                  (%cons 'char-set-unfold
                                                                    (%cons char-set-unfold
                                                                      (%cons 'char-set-unfold!
                                                                        (%cons char-set-unfold!
                                                                          (%cons 'call-with-input-string
                                                                            (%cons call-with-input-string
                                                                              (%cons 'call-with-output-string
                                                                                (%cons call-with-output-string
                                                                                  (%cons 'hash-for-each
                                                                                    (%cons hash-for-each
                                                                                      (%cons 'hash-fold
                                                                                        (%cons hash-fold
                                                                                          (%cons 'hash-for-each-handle
                                                                                            (%cons hash-for-each-handle
                                                                                              (%cons 'hash-map->list
                                                                                                (%cons hash-map->list
                                                                                                  (%cons 'hash-count
                                                                                                    (%cons hash-count
                                                                                                      (%cons 'sort
                                                                                                        (%cons sort
                                                                                                          (%cons 'sort!
                                                                                                            (%cons sort!
                                                                                                              (%cons 'stable-sort
                                                                                                                (%cons stable-sort
                                                                                                                  (%cons 'stable-sort!
                                                                                                                    (%cons stable-sort!
                                                                                                                      (%cons 'restricted-vector-sort!
                                                                                                                        (%cons restricted-vector-sort!
                                                                                                                          (%cons 'sorted?
                                                                                                                            (%cons sorted?
                                                                                                                              (%cons 'merge
                                                                                                                                (%cons merge
                                                                                                                                  (%cons 'merge!
                                                                                                                                    (%cons merge!
                                                                                                                                      (%cons 'array-map!
                                                                                                                                        (%cons array-map!
                                                                                                                                          (%cons 'array-map-in-order!
                                                                                                                                            (%cons array-map!
                                                                                                                                              (%cons 'array-for-each
                                                                                                                                                (%cons array-for-each
                                                                                                                                                  (%cons 'array-index-map!
                                                                                                                                                    (%cons array-index-map!
                                                                                                                                                      (%cons 'eval-string
                                                                                                                                                        (%cons eval-string '())))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))
)SCM";
    SCM kv = eval_string(CORE_BOOT_HO_SCHEME);
    HandleScope hs_es(heap_);
    Handle h_kv = hs_es.create(kv);
    Handle h_es_sym = hs_es.create(make_symbol("eval-string"));
    Handle h_sym = hs_es.create(SCM_BOOL_F);
    Handle h_fn = hs_es.create(SCM_BOOL_F);
    Handle h_arity_sym = hs_es.create(make_symbol("arity"));
    Handle h_ar = hs_es.create(SCM_BOOL_F);
    while (is_pair(h_kv.get()) && is_pair(cdr(h_kv.get()))) {
        h_sym.set(car(h_kv.get()));
        h_fn.set(car(cdr(h_kv.get())));
        define_sym(h_sym, h_fn);
        if (h_sym.get() == h_es_sym.get()) {
            h_ar.set(list3(imm_fixnum(1), imm_fixnum(1), SCM_BOOL_F_R));
            set_procedure_property(h_fn, h_arity_sym, h_ar);
        }
        h_kv.set(cdr(cdr(h_kv.get())));
    }
}

} // namespace guile
