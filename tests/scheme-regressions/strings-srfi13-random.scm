;; Regression test for Rounds 16-20:
;; - A2: All 10 string*=?/string*<? validate 1-arg and trailing non-string arguments
;; - A3: string-split proc predicate evaluates left-to-right and is call/cc re-entrant
;; - A6: SRFI-13 HOFs report accurate wrong-type-arg argument positions
;; - A7: (random subnormal) strictly < n
;; - A8: random-state->datum / datum->random-state preserves Box-Muller normal cache
;; - A9: random:normal-vector! on f64/f32/shared array
;; - A11: char-is-both?
;; - A12: string-xcopy! rejects huge span before allocating

(use-modules (srfi srfi-13))

(define (catch-err-key thunk)
  (catch #t thunk (lambda (key . args) key)))

(define (catch-wta-pos thunk)
  (catch 'wrong-type-arg thunk
         (lambda (key subr msg args data)
           (if (and (pair? args) (integer? (car args))) (car args) args))))

;; A2: string comparison type validation
(define a2-res
  (list (catch-err-key (lambda () (string=? 42)))
        (catch-err-key (lambda () (string<? 42)))
        (catch-err-key (lambda () (string-ci=? 'foo)))
        (catch-err-key (lambda () (string=? "a" "b" 42)))
        (catch-err-key (lambda () (string<? "b" "a" 42)))
        (catch-err-key (lambda () (string-ci>=? "a" "z" 99)))
        (string=? "a")
        (string=? "a" "a" "a")))

;; A3: string-split left-to-right + stateful + call/cc re-entrancy
(define a3-order
  (let ((seen '()))
    (string-split "abc" (lambda (c) (set! seen (cons c seen)) #f))
    (reverse seen)))

(define a3-stateful
  (let ((n 0))
    (string-split "a:b:c"
      (lambda (c) (and (char=? c #\:) (begin (set! n (+ n 1)) (= n 1)))))))

(define a3-callcc
  (let ((saved #f) (results '()))
    (let ((r (string-split "a:b:c"
               (lambda (ch)
                 (if (and (char=? ch #\:) (not saved))
                     (call/cc (lambda (k) (set! saved k) #t))
                     (char=? ch #\:))))))
      (set! results (cons r results))
      (if (and saved (< (length results) 2))
          (saved #f)
          (reverse results)))))

;; A6: accurate arg positions
(define a6-res
  (list (catch-wta-pos (lambda () (string-map char-upcase 42)))
        (catch-wta-pos (lambda () (string-fold cons '() 42)))
        (catch-wta-pos (lambda () (string-index "abc" #\a 'bad)))
        (catch-wta-pos (lambda () (string-map! char-upcase 42)))
        (catch-wta-pos (lambda () (string-for-each display "abc" 'bad)))))

;; A7: subnormal (random 5e-324 rs) strictly < 5e-324
(define a7-ok
  (let ((rs (seed->random-state 1)))
    (let loop ((i 0))
      (if (= i 50) #t
          (let ((r (random 5e-324 rs)))
            (if (and (>= r 0.0) (< r 5e-324))
                (loop (+ i 1))
                #f))))))

;; A8: Box-Muller cache preserved across random-state->datum / datum->random-state
(define a8-ok
  (let ((rs (seed->random-state 42)))
    (random:normal rs) ; populates cached_normal (has_normal = #t)
    (let* ((d (random-state->datum rs))
           (rs2 (datum->random-state d))
           (v1 (random:normal rs))
           (v2 (random:normal rs2))
           (v3 (random:normal rs))
           (v4 (random:normal rs2)))
      (and (= v1 v2) (= v3 v4)))))

;; A9: random:normal-vector! on f64vector / f32vector / shared array
(define a9-ok
  (let* ((rs (seed->random-state 7))
         (v64 (make-f64vector 4 0.0))
         (v32 (make-f32vector 4 0.0))
         (sh (make-shared-array v64 (lambda (i) (list (+ i 1))) '(0 1))))
    (random:normal-vector! v64 rs)
    (random:normal-vector! v32 rs)
    (random:normal-vector! sh rs)
    (and (real? (f64vector-ref v64 0))
         (real? (f32vector-ref v32 3)))))

;; A11: char-is-both?
(define a11-res
  (list (char-is-both? #\a) (char-is-both? #\Z) (char-is-both? #\0)))

;; A12: string-xcopy! rejects huge span instantly without 256 MiB alloc
(define a12-res
  (let ((dst (string-copy "abcd")))
    (list (catch-err-key (lambda () (string-xcopy! dst 1 "x" 0 100000000)))
          dst)))

(write (list a2-res a3-order a3-stateful a3-callcc a6-res a7-ok a8-ok a9-ok a11-res a12-res))
(newline)
