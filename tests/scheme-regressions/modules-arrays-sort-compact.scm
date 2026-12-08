;; Round 10 review regressions:
;; 1. CompactStruct OOB write via standard-eval-closure / module-variable visit_stamp (+156)
;; 2. sym2var_pure / module_variable_pure_rec skipping module binder in eval, bytecode VM & JIT
;; 3. enclose-array of an enclosed array must preserve enclosed immutability
;; 4. bitvector constructors (make-bitvector, bitvector, list->bitvector, make-typed-array 'b) reject non-booleans
;; 5. restricted-vector-sort! supports uniform numeric vectors & 1D shared uniform arrays + GC rooting in sort/merge!

(use-modules (srfi srfi-9) (ice-9 format))

(define (errk th)
  (catch #t th (lambda (k . a) k)))

;; 1. CompactStruct OOB visit_stamp corruption check
(define-record-type <r10-box2>
  (make-r10-box2 a b)
  r10-box2?
  (a r10-box2-a)
  (b r10-box2-b))

(define r10-recs
  (let loop ((i 0) (acc (quote ())))
    (if (= i 64) acc (loop (+ i 1) (cons (make-r10-box2 111 222) acc)))))

(define r10-ec (standard-eval-closure (list-ref r10-recs 32)))
(define r10-ec-res (r10-ec (quote r10-nonexistent-sym) #f))
(define r10-corrupted
  (let loop ((xs r10-recs) (n 0))
    (if (null? xs) n
        (let ((r (car xs)))
          (loop (cdr xs)
                (if (and (= (r10-box2-a r) 111) (= (r10-box2-b r) 222)) n (+ n 1)))))))

;; 2. Module binder shadowing a binding from uses (guile) across eval, bytecode VM & JIT
(define r10-mod (make-module 31 (list (resolve-module (quote (guile))))))
(define r10-custom-var (make-variable 999))
(set-module-binder! r10-mod
                    (lambda (mod sym define?)
                      (if (eq? sym (quote car)) r10-custom-var #f)))

(define r10-eval-val (errk (lambda () (eval (quote car) r10-mod))))
(define r10-hot-fn
  (eval (quote (lambda (n)
                 (let loop ((i 0) (acc 0))
                   (if (= i n) acc (loop (+ i 1) (+ acc car))))))
        r10-mod))
(define r10-vm-val (errk (lambda () (r10-hot-fn 2))))
(define r10-jit-val (errk (lambda () (r10-hot-fn 300))))
;; Also verify do/set! inside custom-binder module AND (ice-9 format) :autoload module ~6,1f!
(define r10-binder-do
  (errk (lambda ()
          (eval (quote (do ((i 0 (+ i 1)) (c #f))
                           ((= i 4) c)
                         (set! c (string-ref "61.5" i))
                         (char-numeric? c)))
                r10-mod))))
(define r10-format-res (format #f "~6,1f" 61.5))

;; 3. enclose-array of an enclosed array must keep sub-arrays enclosed (read-only)
(define r10-a3 (make-array 0 2 2 2))
(define r10-e1 (enclose-array r10-a3 2))
(define r10-e2 (enclose-array r10-e1 1))
(define r10-sub (array-ref r10-e2 0))
(define r10-enclose-err (errk (lambda () (array-set! r10-sub 99 0))))

;; 4. bitvector constructors reject non-booleans (while default 1-arg make-bitvector & *unspecified* still work)
(define r10-bv-results
  (list
   (errk (lambda () (make-bitvector 3 42)))
   (errk (lambda () (bitvector #t 42)))
   (errk (lambda () (list->bitvector (quote (#t 42)))))
   (errk (lambda () (make-typed-array (quote b) 42 3)))
   (equal? (make-bitvector 3) #*000)
   (equal? (make-bitvector 3 #t) #*111)
   (equal? (make-typed-array (quote b) *unspecified* 3) #*000)
   (equal? (make-typed-array (quote b) #t 3) #*111)))

;; 5. restricted-vector-sort! on uniform vectors & 1D shared uniform arrays + merge! GC stress
(define r10-u32 (u32vector 5 8 2 9 1 4))
(define r10-u32-res
  (errk (lambda ()
          (restricted-vector-sort! r10-u32 < 1 5)
          (u32vector->list r10-u32))))

(define r10-f64 (f64vector 5.0 8.0 2.0 1.0 4.0))
(define r10-f64-res
  (errk (lambda ()
          (restricted-vector-sort! r10-f64 < 1 4)
          (f64vector->list r10-f64))))

(define r10-u32-backing (u32vector 99 7 3 9 2 88))
(define r10-u32-shared (make-shared-array r10-u32-backing (lambda (i) (list (+ i 1))) 4))
(define r10-shared-res
  (errk (lambda ()
          (restricted-vector-sort! r10-u32-shared < 0 4)
          (u32vector->list r10-u32-backing))))

(define r10-merge-ok
  (let* ((a (list 1 3 5 7 9 11 13 15))
         (b (list 2 4 6 8 10 12 14 16))
         (m (merge! a b <)))
    (equal? m (quote (1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16)))))

(write
 (list (list r10-ec-res r10-corrupted)
       (list r10-eval-val r10-vm-val r10-jit-val r10-binder-do r10-format-res)
       r10-enclose-err
       r10-bv-results
       (list r10-u32-res r10-f64-res r10-shared-res r10-merge-ok)))
(newline)
