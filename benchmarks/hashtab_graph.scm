; hashtab_graph -- Symbolic compiler scope & dependency graph pattern:
; heavy hashq-set!/hashq-ref, hash-set!/hash-ref, memq, assq, reverse, append.
(define (make-sym-vec n)
  (let ((v (make-vector n #f)))
    (let loop ((i 0))
      (if (= i n)
          v
          (begin
            (vector-set! v i (string->symbol (string-append "node_" (number->string i))))
            (loop (+ i 1)))))))

(define (run-graph n-nodes)
  (let ((syms (make-sym-vec n-nodes))
        (adj (make-hash-table 1021))
        (meta (make-hash-table 1021))
        (visited (make-hash-table 1021)))
    (let build ((i 0))
      (if (< i n-nodes)
          (let* ((s (vector-ref syms i))
                 (e1 (vector-ref syms (modulo (+ (* i 3) 1) n-nodes)))
                 (e2 (vector-ref syms (modulo (+ (* i 7) 5) n-nodes)))
                 (e3 (vector-ref syms (modulo (+ (* i 13) 11) n-nodes)))
                 (edges (list e1 e2 e3)))
            (hashq-set! adj s edges)
            (hash-set! meta (symbol->string s) (list (cons 'id i) (cons 'deg 3)))
            (build (+ i 1)))))
    ;; Repeated BFS-like traversal + alist/memq checks
    (let outer ((round 0) (acc 0))
      (if (= round 100)
          acc
          (let ((start (vector-ref syms (modulo (* round 97) n-nodes))))
            (let bfs ((work (list start)) (seen '()) (steps 0) (sum 0))
              (if (or (null? work) (>= steps 600))
                  (outer (+ round 1) (+ acc sum (length (reverse seen))))
                  (let ((cur (car work))
                        (rest (cdr work)))
                    (if (and (hashq-ref visited cur #f) (= (hashq-ref visited cur 0) (+ round 1)))
                        (bfs rest seen steps sum)
                        (begin
                          (hashq-set! visited cur (+ round 1))
                          (let* ((nbrs (hashq-ref adj cur '()))
                                 (info (hash-ref meta (symbol->string cur) '()))
                                 (id-pair (assq 'id info))
                                 (id (if id-pair (cdr id-pair) 0))
                                 (next-work (if (memq cur nbrs) rest (append nbrs rest))))
                            (bfs next-work (cons cur seen) (+ steps 1) (+ sum id)))))))))))))

(display (run-graph 1200))
(newline)
