;; Reproduces: Variadic/0-arg `string=?` & `char=?`, `#\ht` char name, `array-copy!`
;;             distinct lower bounds, `dimensions->uniform-array` prototype mapping,
;;             `array-in-bounds?` arity, `transpose-array` disjoint empty bounds,
;;             1D shared `vector?` & `vector-move-left!`, `sort` on weak-vectors,
;;             `call/cc` re-entry in SRFI-13 `string-count`, SRFI-1 `drop-right!` k=0,
;;             and SRFI-14 `char-set-cursor-next` negative cursor check
;;             (src/strings.cpp:235; src/chars.cpp:37, 94; src/arrays.cpp:649, 748, 803, 959;
;;              src/vectors.cpp:36, 213; src/sort.cpp:25; src/srfi1_60.cpp:231; src/srfi13_14.cpp:324, 833)

(use-modules (srfi srfi-1) (srfi srfi-13) (srfi srfi-14) (ice-9 weak-vector))

(write
 (list
  ;; 1. Variadic/0-arg string=? & char=? and Guile 1.8 #\ht character print name
  (catch #t (lambda () (string=? "a" "a" "a")) (lambda (k . a) k))
  (catch #t (lambda () (char=?)) (lambda (k . a) k))
  (object->string #\tab)
  ;; 2. array-copy! between equal-length arrays at distinct non-zero lower bounds
  (catch #t
    (lambda ()
      (let ((s (make-array 'a '(2 3))) (t (make-array 'x '(7 8))))
        (array-copy! s t)
        (array->list t)))
    (lambda (k . a) k))
  ;; 3. dimensions->uniform-array maps prototype #t -> bitvector
  (bitvector? (dimensions->uniform-array 2 #t))
  ;; 4. array-in-bounds? wrong rank raises wrong-number-of-args; transpose-array clamps empty disjoint bounds
  (catch #t (lambda () (array-in-bounds? #(1 2) 0 0)) (lambda (k . a) k))
  (array-dimensions (transpose-array (make-array 'x '(0 1) '(5 6)) 0 0))
  ;; 5. 1D 0-based shared array satisfies vector? and works in vector-move-left!; weak-vector satisfies array? & sort
  (let ((s (make-shared-array #(10 20 30) list 2)))
    (list (vector? s)
          (array? (make-weak-vector 2))
          (catch #t
            (lambda ()
              (let ((d (vector 0 0 0)))
                (vector-move-left! s 0 2 d 0)
                d))
            (lambda (k . a) k))))
  (catch #t (lambda () (vector->list (sort (weak-vector 3 1 2) <))) (lambda (k . a) k))
  ;; 6. Re-entering a call/cc continuation captured inside SRFI-13 string-count
  (let ((saved #f) (first? #t) (out '()))
    (let ((n (string-count "ab"
                           (lambda (ch)
                             (if (char=? ch #\a)
                                 (call/cc (lambda (k) (set! saved k) #t))
                                 #t)))))
      (set! out (cons n out))
      (if first?
          (begin (set! first? #f) (saved #f))
          (reverse out))))
  ;; 7. SRFI-1 drop-right! with k=0 preserves dotted tail; SRFI-14 char-set-cursor-next rejects negative cursor
  (drop-right! (cons* 1 2 3 'd) 0)
  (catch #t (lambda () (char-set-cursor-next (char-set #\a) -5)) (lambda (k . a) k))))
(newline)
