;; Review R110:
;; 1. Top-level multi-expression cond/case bodies must snapshot forms into a VectorObj
;;    via unified FnCompiler::emit_top_begin (not raw list -> corrupt top-level begin state).
;; 2. Shipped stdlib modules using top-level multi-expression cond must import cleanly.
;; 3. JIT hot loops calling copy-tree (with active after-gc-hook) and stat on buffered
;;    output ports must never violate JIT leaf re-entrancy / flush contracts.

(cond
  (#f 'nope)
  (#t
   (define top-a 11)
   (define top-b (+ top-a 31))))

(case 'hit
  ((miss) 'nope)
  ((hit)
   (define top-c 100)
   (define top-d (+ top-c 23))))

;; Shipped stdlib modules that rely on top-level multi-expression cond
(use-modules (ice-9 debugging ice-9-debugger-extensions)
             (ice-9 debugging trace)
             (ice-9 gds-client))

;; JIT hot loop: copy-tree (>=5000 pairs) while after-gc-hook mutates a global
(define gc-hook-hits 0)
(define (bump-gc-hits) (set! gc-hook-hits (+ gc-hook-hits 1)))
(add-hook! after-gc-hook bump-gc-hits)

(define (make-big-list n)
  (let loop ((i 0) (acc '()))
    (if (= i n) acc (loop (+ i 1) (cons i acc)))))

(define big (make-big-list 5000))

(define (hot-copy-tree k)
  (let loop ((i 0) (last #f))
    (if (= i k)
        (length last)
        (loop (+ i 1) (copy-tree big)))))

(define copy-res (hot-copy-tree 8))
(remove-hook! after-gc-hook bump-gc-hits)

;; JIT hot loop: stat on a buffered output file port must flush buffered bytes first
(define stat-tmp "r110_stat_flush.tmp")
(define (hot-stat-flush k)
  (let loop ((i 0) (sz 0))
    (if (= i k)
        sz
        (let ((p (open-output-file stat-tmp)))
          (display "hello-world" p)
          (let ((st (stat p)))
            (close-output-port p)
            (loop (+ i 1) (stat:size st)))))))

(define stat-sz (hot-stat-flush 6))
(if (file-exists? stat-tmp) (delete-file stat-tmp))

(write (list top-a top-b top-c top-d copy-res stat-sz))
(newline)
