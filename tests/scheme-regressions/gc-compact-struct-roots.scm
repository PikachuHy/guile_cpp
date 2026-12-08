;; Round 3 adversarial review regression test:
;; 1) CompactStruct held only in JIT register / spill slot across Minor + Major GC
;;    (blk_contains_exact_obj previously omitted ObjTag::Struct -> silent UAF overwrite!)
;; 2) CompactStruct held in nested JIT caller frame across callee allocations & GC
;; 3) CompactStruct with young pair fields surviving Minor + Major GC

(use-modules (srfi srfi-9))

(define-record-type <box2>
  (make-box2 a b)
  box2?
  (a box2-a set-box2-a!)
  (b box2-b set-box2-b!))

;; --- Test 1: CompactStruct in single JIT loop across 300k record allocations ---
(define (test-uaf-loop n)
  (let lp0 ((j 0))
    (if (< j 5000)
        (begin (make-box2 j j) (lp0 (+ j 1)))))
  (let ((r (make-box2 11111 22222)))
    (let lp ((i 0) (acc 0))
      (if (= i n)
          (list (box2? r) (box2-a r) (box2-b r) acc)
          (let ((tmp (make-box2 99999 88888)))
            (lp (+ i 1) (+ acc (box2-a tmp))))))))

(let lp ((k 0))
  (if (< k 50)
      (begin (test-uaf-loop 10) (lp (+ k 1)))))

(write (list 'uaf-loop (test-uaf-loop 300000)))
(newline)

;; --- Test 2: CompactStruct held in JIT caller frame across callee allocations ---
(define (burn-records n)
  (let lp ((i 0) (acc 0))
    (if (= i n)
        acc
        (let ((tmp (make-box2 77777 66666)))
          (lp (+ i 1) (+ acc (box2-a tmp)))))))

(define (test-uaf-frame n)
  (burn-records 5000)
  (let ((r1 (make-box2 (cons 'k1 101) (cons 'v1 202)))
        (r2 (make-box2 (cons 'k2 303) (cons 'v2 404))))
    (let ((s (burn-records n)))
      (list (box2? r1) (box2-a r1) (box2-b r1)
            (box2? r2) (box2-a r2) (box2-b r2)
            s))))

(let lp ((k 0))
  (if (< k 50)
      (begin (test-uaf-frame 10) (lp (+ k 1)))))

(write (list 'uaf-frame (test-uaf-frame 250000)))
(newline)

;; --- Test 3: CompactStruct mutation + old->young write barrier under GC ---
(define (test-uaf-mutate n)
  (let ((holder (make-box2 #f #f)))
    (gc)
    (let lp ((i 0))
      (if (= i n)
          (list (box2? holder) (box2-a holder) (box2-b holder))
          (let ((inner (make-box2 (cons 'a i) (cons 'b (+ i 1)))))
            (set-box2-a! holder inner)
            (set-box2-b! holder (cons 'tail i))
            (burn-records 200)
            (lp (+ i 1)))))))

(let lp ((k 0))
  (if (< k 40)
      (begin (test-uaf-mutate 2) (lp (+ k 1)))))

(let ((res (test-uaf-mutate 50)))
  (write (list 'uaf-mutate
               (car res)
               (box2? (cadr res))
               (box2-a (cadr res))
               (box2-b (cadr res))
               (caddr res)))
  (newline))
