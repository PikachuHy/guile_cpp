;; srfi9_record_pass.scm -- SRFI-9 record-heavy AST/IR rewrite & mutation pass
;; Exercises nursery struct allocation, record predicates/accessors/mutators,
;; and generational write barriers.
(use-modules (srfi srfi-9))

(define-record-type <ir-inst>
  (make-ir-inst op dst a b c flags)
  ir-inst?
  (op ir-inst-op)
  (dst ir-inst-dst)
  (a ir-inst-a set-ir-inst-a!)
  (b ir-inst-b set-ir-inst-b!)
  (c ir-inst-c set-ir-inst-c!)
  (flags ir-inst-flags set-ir-inst-flags!))

(define-record-type <ir-block>
  (make-ir-block id insts succs live-in live-out)
  ir-block?
  (id ir-block-id)
  (insts ir-block-insts set-ir-block-insts!)
  (succs ir-block-succs)
  (live-in ir-block-live-in set-ir-block-live-in!)
  (live-out ir-block-live-out set-ir-block-live-out!))

(define (build-block id n)
  (let loop ((i 0) (acc '()))
    (if (= i n)
        (make-ir-block id (reverse acc) (list (+ id 1) (+ id 2)) 0 0)
        (let ((op (case (modulo i 4)
                    ((0) 'add) ((1) 'sub) ((2) 'mul) (else 'load))))
          (loop (+ i 1)
                (cons (make-ir-inst op i (+ i 1) (+ i 2) #f (modulo i 7)) acc))))))

(define (rewrite-pass blocks)
  (let ((checksum 0))
    (for-each
     (lambda (blk)
       (if (ir-block? blk)
           (let ((live (ir-block-live-in blk)))
             (for-each
              (lambda (inst)
                (if (ir-inst? inst)
                    (let ((a (ir-inst-a inst))
                          (b (ir-inst-b inst))
                          (fl (ir-inst-flags inst)))
                      (set-ir-inst-a! inst (+ a 1))
                      (set-ir-inst-b! inst (+ b fl))
                      (set-ir-inst-flags! inst (modulo (+ fl 3) 16))
                      (set! live (+ live (ir-inst-dst inst) a fl)))))
              (ir-block-insts blk))
             (set-ir-block-live-out! blk live)
             (set! checksum (+ checksum (modulo live 65521))))))
     blocks)
    checksum))

(define (run-bench rounds)
  (let ((blocks (let loop ((i 0) (acc '()))
                  (if (= i 40) (reverse acc) (loop (+ i 1) (cons (build-block i 40) acc)))))
        (total 0))
    (do ((r 0 (+ r 1))) ((= r rounds))
      (set! total (+ total (rewrite-pass blocks))))
    total))

(display (run-bench 400))
(newline)
