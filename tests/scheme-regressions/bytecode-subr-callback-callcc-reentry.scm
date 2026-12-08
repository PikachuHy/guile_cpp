;; Regression: Bytecode VM L_CALL on SubrObjs (GOOPS-extended primitive-generics,
;; string-compare, environment-fold, etc.) must snapshot active bytecode frames,
;; and environment-fold must be call/cc re-entrant across remaining bindings.
(use-modules (oop goops) (srfi srfi-13))

;; 1. Compiled bytecode caller invoking GOOPS-extended primitive-generic `abs`
(define-class <wrapped-num> ()
  (v #:init-value 0 #:init-keyword #:v #:accessor wn-v))

(define (compiled-abs-caller x)
  (+ 100 (abs x)))

(compiled-abs-caller -5)
(compiled-abs-caller -5)

(enable-primitive-generic! abs)
(define k-abs #f)
(define-method (abs (a <wrapped-num>))
  (if (not k-abs)
      (call/cc (lambda (k) (set! k-abs k) (wn-v a)))
      (wn-v a)))

(define out-abs '())
(let ((r (compiled-abs-caller (make <wrapped-num> #:v 7))))
  (set! out-abs (cons r out-abs))
  (if (= (length out-abs) 1)
      (k-abs 42)))

;; 2. Compiled bytecode caller invoking `string-compare` with call/cc re-entry
(define (compiled-scmp a b lt eq gt)
  (+ 1000 (string-compare a b lt eq gt)))

(compiled-scmp "a" "b" identity identity identity)
(compiled-scmp "a" "b" identity identity identity)

(define k-scmp #f)
(define out-scmp '())
(let ((r (compiled-scmp "abc" "abd"
                        (lambda (idx)
                          (if (not k-scmp)
                              (call/cc (lambda (k) (set! k-scmp k) idx))
                              idx))
                        identity identity)))
  (set! out-scmp (cons r out-scmp))
  (if (= (length out-scmp) 1)
      (k-scmp 55)))

;; 3. Compiled bytecode caller invoking `environment-fold` (both bindings = 15 so order-independent)
(define (compiled-efold env fn init)
  (cons 'done (environment-fold env fn init)))

(define env0 (make-leaf-environment))
(environment-define env0 'a 15)
(environment-define env0 'b 15)

(compiled-efold env0 (lambda (s v acc) (+ v acc)) 0)
(compiled-efold env0 (lambda (s v acc) (+ v acc)) 0)

(define k-efold #f)
(define out-efold '())
(let ((r (compiled-efold env0
                         (lambda (s v acc)
                           (if (not k-efold)
                               (call/cc (lambda (k) (set! k-efold k) (+ v acc)))
                               (+ v acc)))
                         0)))
  (set! out-efold (cons r out-efold))
  (if (= (length out-efold) 1)
      (k-efold 100)))

(write (list (reverse out-abs) (reverse out-scmp) (reverse out-efold)))
(newline)
