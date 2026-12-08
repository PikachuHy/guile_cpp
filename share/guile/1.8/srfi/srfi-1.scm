;;; srfi-1.scm --- List Library

;; 	Copyright (C) 2001, 2002, 2003, 2004, 2005, 2006 Free Software Foundation, Inc.
;;
;; This library is free software; you can redistribute it and/or
;; modify it under the terms of the GNU Lesser General Public
;; License as published by the Free Software Foundation; either
;; version 2.1 of the License, or (at your option) any later version.
;; 
;; This library is distributed in the hope that it will be useful,
;; but WITHOUT ANY WARRANTY; without even the implied warranty of
;; MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
;; Lesser General Public License for more details.
;; 
;; You should have received a copy of the GNU Lesser General Public
;; License along with this library; if not, write to the Free Software
;; Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA

;;; Author: Martin Grabmueller <mgrabmue@cs.tu-berlin.de>
;;; Date: 2001-06-06

;;; Commentary:

;; This is an implementation of SRFI-1 (List Library).
;;
;; All procedures defined in SRFI-1, which are not already defined in
;; the Guile core library, are exported.  The procedures in this
;; implementation work, but they have not been tuned for speed or
;; memory usage.
;;
;; This module is fully documented in the Guile Reference Manual.

;;; Code:

(define-module (srfi srfi-1)
  :export (
;;; Constructors
 ;; cons				<= in the core
 ;; list				<= in the core
 xcons
 ;; cons*				<= in the core
 ;; make-list				<= in the core
 list-tabulate
 list-copy
 circular-list
 ;; iota				; Extended.

;;; Predicates
 proper-list?
 circular-list?
 dotted-list?
 ;; pair?				<= in the core
 ;; null?				<= in the core
 null-list?
 not-pair?
 list=

;;; Selectors
 ;; car					<= in the core
 ;; cdr					<= in the core
 ;; caar				<= in the core
 ;; cadr				<= in the core
 ;; cdar				<= in the core
 ;; cddr				<= in the core
 ;; caaar				<= in the core
 ;; caadr				<= in the core
 ;; cadar				<= in the core
 ;; caddr				<= in the core
 ;; cdaar				<= in the core
 ;; cdadr				<= in the core
 ;; cddar				<= in the core
 ;; cdddr				<= in the core
 ;; caaaar				<= in the core
 ;; caaadr				<= in the core
 ;; caadar				<= in the core
 ;; caaddr				<= in the core
 ;; cadaar				<= in the core
 ;; cadadr				<= in the core
 ;; caddar				<= in the core
 ;; cadddr				<= in the core
 ;; cdaaar				<= in the core
 ;; cdaadr				<= in the core
 ;; cdadar				<= in the core
 ;; cdaddr				<= in the core
 ;; cddaar				<= in the core
 ;; cddadr				<= in the core
 ;; cdddar				<= in the core
 ;; cddddr				<= in the core
 ;; list-ref				<= in the core
 first
 second
 third
 fourth
 fifth
 sixth
 seventh
 eighth
 ninth
 tenth
 car+cdr
 take
 drop
 take-right
 drop-right
 take!
 drop-right!
 split-at
 split-at!
 last
 ;; last-pair				<= in the core

;;; Miscelleneous: length, append, concatenate, reverse, zip & count
 ;; length				<= in the core
 length+
 ;; append				<= in the core
 ;; append!				<= in the core
 concatenate
 concatenate!
 ;; reverse				<= in the core
 ;; reverse!				<= in the core
 append-reverse
 append-reverse!
 zip
 unzip1
 unzip2
 unzip3
 unzip4
 unzip5
 count

;;; Fold, unfold & map
 fold
 fold-right
 pair-fold
 pair-fold-right
 reduce
 reduce-right
 unfold
 unfold-right
 ;; map					; Extended.
 ;; for-each				; Extended.
 append-map
 append-map!
 map!
 ;; map-in-order			; Extended.
 pair-for-each
 filter-map

;;; Filtering & partitioning
 ;; filter				<= in the core
 partition
 remove
 ;; filter!				<= in the core
 partition!
 remove!

;;; Searching
 find
 find-tail
 take-while
 take-while!
 drop-while
 span
 span!
 break
 break!
 any
 every
 ;; list-index				; Extended.
 ;; member				; Extended.
 ;; memq				<= in the core
 ;; memv				<= in the core

;;; Deletion
 ;; delete				; Extended.
 ;; delete!				; Extended.
 delete-duplicates
 delete-duplicates!

;;; Association lists
 ;; assoc				; Extended.
 ;; assq				<= in the core
 ;; assv				<= in the core
 alist-cons
 alist-copy
 alist-delete
 alist-delete!

;;; Set operations on lists
 lset<=
 lset=
 lset-adjoin
 lset-union
 lset-intersection
 lset-difference
 lset-xor
 lset-diff+intersection
 lset-union!
 lset-intersection!
 lset-difference!
 lset-xor!
 lset-diff+intersection!

;;; Primitive side-effects
 ;; set-car!				<= in the core
 ;; set-cdr!				<= in the core
 )
  :re-export (cons list cons* make-list pair? null?
	      car cdr caar cadr cdar cddr
	      caaar caadr cadar caddr cdaar cdadr cddar cdddr
	      caaaar caaadr caadar caaddr cadaar cadadr caddar cadddr
	      cdaaar cdaadr cdadar cdaddr cddaar cddadr cdddar cddddr
	      list-ref last-pair length append append! reverse reverse!
	      filter filter! memq memv assq assv set-car! set-cdr!)
  :replace (iota map for-each map-in-order list-copy list-index member
	    delete delete! assoc)
  )

(cond-expand-provide (current-module) '(srfi-1))

;; Load the compiled primitives from the shared library.
;;
(load-extension "libguile-srfi-srfi-1-v-3" "scm_init_srfi_1")


;;; Constructors

;; internal helper, similar to (scsh utilities) check-arg.
(define (check-arg-type pred arg caller)
  (if (pred arg)
      arg
      (scm-error 'wrong-type-arg caller
		 "Wrong type argument: ~S" (list arg) '())))

;; the srfi spec doesn't seem to forbid inexact integers.
(define (non-negative-integer? x) (and (integer? x) (>= x 0)))



(define (circular-list elt1 . elts)
  (set! elts (cons elt1 elts))
  (set-cdr! (last-pair elts) elts)
  elts)

(define (iota count . rest)
  (check-arg-type non-negative-integer? count "iota")
  (if (> count 16777216)
      (%srfi1-out-of-range "iota" count))
  (let ((start (if (pair? rest) (car rest) 0))
	(step (if (and (pair? rest) (pair? (cdr rest))) (cadr rest) 1)))
    (let lp ((n 0) (acc '()))
      (if (= n count)
	(reverse! acc)
	(lp (+ n 1) (cons (+ start (* n step)) acc))))))

;;; Predicates

(define (proper-list? x)
  (list? x))

(define (circular-list? x)
  (if (not-pair? x)
    #f
    (let lp ((hare (cdr x)) (tortoise x))
      (if (not-pair? hare)
	#f
	(let ((hare (cdr hare)))
	  (if (not-pair? hare)
	    #f
	    (if (eq? hare tortoise)
	      #t
	      (lp (cdr hare) (cdr tortoise)))))))))

(define (dotted-list? x)
  (cond
    ((null? x) #f)
    ((not-pair? x) #t)
    (else
     (let lp ((hare (cdr x)) (tortoise x))
       (cond
	 ((null? hare) #f)
	 ((not-pair? hare) #t)
	 (else
	  (let ((hare (cdr hare)))
	    (cond
	      ((null? hare) #f)
	      ((not-pair? hare) #t)
	      ((eq? hare tortoise) #f)
	      (else
	       (lp (cdr hare) (cdr tortoise)))))))))))

(define (null-list? x)
  (cond
    ((proper-list? x)
     (null? x))
    ((circular-list? x)
     #f)
    (else
     (error "not a proper list in null-list?"))))

;; Shared per-list Brent cycle helpers for multi-list SRFI-1 combinators
(define (%srfi1-make-cyc-flags ls)
  (let lp ((xs ls) (acc '()))
    (if (null? xs) acc (lp (cdr xs) (cons #f acc)))))

(define (%srfi1-brent-update-cycs ls tls cycs)
  (let lp ((xs ls) (ts tls) (cs cycs) (rev '()) (all-cyc #t))
    (if (null? xs)
        (cons (reverse! rev) all-cyc)
        (let ((nc (or (car cs) (and (pair? (car xs)) (eq? (car xs) (car ts))))))
          (lp (cdr xs) (cdr ts) (cdr cs) (cons nc rev) (and all-cyc nc))))))

(define (list= elt= . rest)
  (define (lists-equal a0 b0)
    (let lp ((a a0) (b b0) (ta a0) (tb b0) (ca #f) (cb #f) (power 1) (lam 0))
      (cond ((null? a) (null? b))
            ((null? b) #f)
            ((not (pair? a)) (%srfi1-wrong-type-arg "list=" 2 a0 "proper list"))
            ((not (pair? b)) (%srfi1-wrong-type-arg "list=" 3 b0 "proper list"))
            (else
             (and (elt= (car a) (car b))
                  (let ((na (cdr a)) (nb (cdr b)) (nlam (+ lam 1)))
                    (if (eqv? nlam power)
                        (lp na nb na nb #f #f (+ power power) 0)
                        (let ((nca (or ca (and (pair? na) (eq? na ta))))
                              (ncb (or cb (and (pair? nb) (eq? nb tb)))))
                          (if (and nca ncb)
                              (%srfi1-wrong-type-arg "list=" 2 a0 "proper list")
                              (lp na nb ta tb nca ncb power nlam))))))))))
  (or (null? rest)
      (let lp ((lists rest))
	(or (null? (cdr lists))
	    (and (lists-equal (car lists) (cadr lists))
		 (lp (cdr lists)))))))

;;; Selectors

(define first car)
(define second cadr)
(define third caddr)
(define fourth cadddr)

(define take list-head)
(define drop list-tail)

;;; Miscelleneous: length, append, concatenate, reverse, zip & count

(define (zip clist1 . rest)
  (let* ((init-ls (cons clist1 rest))
         (init-cycs (%srfi1-make-cyc-flags init-ls)))
    (let lp ((l init-ls) (tl init-ls) (cycs init-cycs) (power 1) (lam 0) (acc '()))
      (if (any1 null? l)
          (reverse! acc)
          (let ((next-l (map1 cdr l)) (nacc (cons (map1 car l) acc)) (nlam (+ lam 1)))
            (if (eqv? nlam power)
                (lp next-l next-l init-cycs (+ power power) 0 nacc)
                (let ((u (%srfi1-brent-update-cycs next-l tl cycs)))
                  (if (cdr u)
                      (%srfi1-wrong-type-arg "zip" 1 clist1 "proper list")
                      (lp next-l tl (car u) power nlam nacc)))))))))


(define (unzip1 l)
  (map1 first l))
(define (unzip2 l)
  (values (map1 first l) (map1 second l)))
(define (unzip3 l)
  (values (map1 first l) (map1 second l) (map1 third l)))
(define (unzip4 l)
  (values (map1 first l) (map1 second l) (map1 third l) (map1 fourth l)))
(define (unzip5 l)
  (values (map1 first l) (map1 second l) (map1 third l) (map1 fourth l)
	  (map1 fifth l)))

;;; Fold, unfold & map

(define (fold-right kons knil clist1 . rest)
  (if (null? rest)
      (let f ((list1 clist1) (tort clist1) (power 1) (lam 0))
        (cond ((null? list1) knil)
              ((not (pair? list1)) (%srfi1-wrong-type-arg "fold-right" 3 clist1 "proper list"))
              (else
               (let ((elt (car list1)) (nxt (cdr list1)) (nlam (+ lam 1)))
                 (if (eqv? nlam power)
                     (kons elt (f nxt nxt (+ power power) 0))
                     (if (eq? nxt tort)
                         (%srfi1-wrong-type-arg "fold-right" 3 clist1 "proper list")
                         (kons elt (f nxt tort power nlam))))))))
      (let* ((init-ls (cons clist1 rest))
             (init-cycs (%srfi1-make-cyc-flags init-ls)))
        (let f ((lists init-ls) (tl init-ls) (cycs init-cycs) (power 1) (lam 0))
          (if (any1 null? lists)
              knil
              (let ((cars (map1 car lists)) (next-ls (map1 cdr lists)) (nlam (+ lam 1)))
                (let ((rec
                       (if (eqv? nlam power)
                           (f next-ls next-ls init-cycs (+ power power) 0)
                           (let ((u (%srfi1-brent-update-cycs next-ls tl cycs)))
                             (if (cdr u)
                                 (%srfi1-wrong-type-arg "fold-right" 3 clist1 "proper list")
                                 (f next-ls tl (car u) power nlam))))))
                  (apply kons (append! cars (list rec))))))))))

(define (pair-fold kons knil clist1 . rest)
  (if (null? rest)
      (let f ((knil knil) (list1 clist1) (tort clist1) (power 1) (lam 0))
        (cond ((null? list1) knil)
              ((not (pair? list1)) (%srfi1-wrong-type-arg "pair-fold" 3 clist1 "proper list"))
              (else
               (let ((tail (cdr list1)) (nlam (+ lam 1)))
                 (let ((nknil (kons list1 knil)))
                   (if (eqv? nlam power)
                       (f nknil tail tail (+ power power) 0)
                       (if (eq? tail tort)
                           (%srfi1-wrong-type-arg "pair-fold" 3 clist1 "proper list")
                           (f nknil tail tort power nlam))))))))
      (let* ((init-ls (cons clist1 rest))
             (init-cycs (%srfi1-make-cyc-flags init-ls)))
        (let f ((knil knil) (lists init-ls) (tl init-ls) (cycs init-cycs) (power 1) (lam 0))
          (if (any1 null? lists)
              knil
              (let ((tails (map1 cdr lists)) (nlam (+ lam 1)))
                (let ((nknil (apply kons (append! lists (list knil)))))
                  (if (eqv? nlam power)
                      (f nknil tails tails init-cycs (+ power power) 0)
                      (let ((u (%srfi1-brent-update-cycs tails tl cycs)))
                        (if (cdr u)
                            (%srfi1-wrong-type-arg "pair-fold" 3 clist1 "proper list")
                            (f nknil tails tl (car u) power nlam)))))))))))


(define (pair-fold-right kons knil clist1 . rest)
  (if (null? rest)
      (let f ((list1 clist1) (tort clist1) (power 1) (lam 0))
        (cond ((null? list1) knil)
              ((not (pair? list1)) (%srfi1-wrong-type-arg "pair-fold-right" 3 clist1 "proper list"))
              (else
               (let ((nxt (cdr list1)) (nlam (+ lam 1)))
                 (if (eqv? nlam power)
                     (kons list1 (f nxt nxt (+ power power) 0))
                     (if (eq? nxt tort)
                         (%srfi1-wrong-type-arg "pair-fold-right" 3 clist1 "proper list")
                         (kons list1 (f nxt tort power nlam))))))))
      (let* ((init-ls (cons clist1 rest))
             (init-cycs (%srfi1-make-cyc-flags init-ls)))
        (let f ((lists init-ls) (tl init-ls) (cycs init-cycs) (power 1) (lam 0))
          (if (any1 null? lists)
              knil
              (let ((next-ls (map1 cdr lists)) (nlam (+ lam 1)))
                (let ((rec
                       (if (eqv? nlam power)
                           (f next-ls next-ls init-cycs (+ power power) 0)
                           (let ((u (%srfi1-brent-update-cycs next-ls tl cycs)))
                             (if (cdr u)
                                 (%srfi1-wrong-type-arg "pair-fold-right" 3 clist1 "proper list")
                                 (f next-ls tl (car u) power nlam))))))
                  (apply kons (append! lists (list rec))))))))))

(define (unfold p f g seed . rest)
  (let ((tail-gen (if (pair? rest)
		      (if (pair? (cdr rest))
			  (scm-error 'wrong-number-of-args
				     "unfold" "too many arguments" '() '())
			  (car rest))
		      (lambda (x) '()))))
    (let uf ((seed seed))
      (if (p seed)
	  (tail-gen seed)
	  (cons (f seed)
		(uf (g seed)))))))

(define (unfold-right p f g seed . rest)
  (let ((tail (if (pair? rest)
		  (if (pair? (cdr rest))
		      (scm-error 'wrong-number-of-args
				     "unfold-right" "too many arguments" '()
				     '())
		      (car rest))
		      '())))
    (let uf ((seed seed) (lis tail))
      (if (p seed)
	  lis
	  (uf (g seed) (cons (f seed) lis))))))


;; Internal helper procedure.  Map `f' over the single list `ls'.
;;
(define map1 map)

(define (append-map f clist1 . rest)
  (concatenate (apply map f clist1 rest)))
  
(define (append-map! f clist1 . rest)
  (concatenate! (apply map f clist1 rest)))

;; OPTIMIZE-ME: Re-use cons cells of list1
(define map! map)

(define (pair-for-each f clist1 . rest)
  (if (null? rest)
      (let lp ((l clist1) (tort clist1) (power 1) (lam 0))
        (cond ((null? l) (if #f #f))
              ((not (pair? l)) (%srfi1-wrong-type-arg "pair-for-each" 2 clist1 "proper list"))
              (else
               (let ((nxt (cdr l)) (nlam (+ lam 1)))
                 (f l)
                 (if (eqv? nlam power)
                     (lp nxt nxt (+ power power) 0)
                     (if (eq? nxt tort)
                         (%srfi1-wrong-type-arg "pair-for-each" 2 clist1 "proper list")
                         (lp nxt tort power nlam)))))))
      (let* ((init-ls (cons clist1 rest))
             (init-cycs (%srfi1-make-cyc-flags init-ls)))
        (let lp ((l init-ls) (tl init-ls) (cycs init-cycs) (power 1) (lam 0))
          (if (any1 null? l)
              (if #f #f)
              (let ((next-l (map1 cdr l)) (nlam (+ lam 1)))
                (apply f l)
                (if (eqv? nlam power)
                    (lp next-l next-l init-cycs (+ power power) 0)
                    (let ((u (%srfi1-brent-update-cycs next-l tl cycs)))
                      (if (cdr u)
                          (%srfi1-wrong-type-arg "pair-for-each" 2 clist1 "proper list")
                          (lp next-l tl (car u) power nlam))))))))))

;;; Searching

(define (any pred ls . lists)
  (if (null? lists)
      (any1 pred ls)
      (if (null? (cdr lists))
          (let ((b0 (car lists)))
            (let lp ((a ls) (b b0) (ta ls) (tb b0) (ca #f) (cb #f) (power 1) (lam 0))
              (cond ((or (null? a) (null? b)) #f)
                    ((not (pair? a)) (%srfi1-wrong-type-arg "any" 2 ls "proper list"))
                    ((not (pair? b)) (%srfi1-wrong-type-arg "any" 3 b0 "proper list"))
                    ((or (null? (cdr a)) (null? (cdr b)))
                     (pred (car a) (car b)))
                    (else
                     (or (pred (car a) (car b))
                         (let ((na (cdr a)) (nb (cdr b)) (nlam (+ lam 1)))
                           (if (eqv? nlam power)
                               (lp na nb na nb #f #f (+ power power) 0)
                               (let ((nca (or ca (and (pair? na) (eq? na ta))))
                                     (ncb (or cb (and (pair? nb) (eq? nb tb)))))
                                 (if (and nca ncb)
                                     (%srfi1-wrong-type-arg "any" 2 ls "proper list")
                                     (lp na nb ta tb nca ncb power nlam))))))))))
          (let* ((init-ls (cons ls lists))
                 (init-cycs (%srfi1-make-cyc-flags init-ls)))
            (let lp ((lists init-ls) (tls init-ls) (cycs init-cycs) (power 1) (lam 0))
	      (cond ((any1 null? lists)
	             #f)
	            ((any1 null? (map1 cdr lists))
	             (apply pred (map1 car lists)))
	            (else
	             (or (apply pred (map1 car lists))
                         (let ((next-ls (map1 cdr lists)) (nlam (+ lam 1)))
                           (if (eqv? nlam power)
                               (lp next-ls next-ls init-cycs (+ power power) 0)
                               (let ((u (%srfi1-brent-update-cycs next-ls tls cycs)))
                                 (if (cdr u)
                                     (%srfi1-wrong-type-arg "any" 2 ls "proper list")
                                     (lp next-ls tls (car u) power nlam)))))))))))))

(define (any1 pred ls)
  (let lp ((cur ls) (tort ls) (power 1) (lam 0))
    (cond ((null? cur)
	   #f)
	  ((not (pair? cur))
	   (%srfi1-wrong-type-arg "any" 2 ls "proper list"))
	  ((null? (cdr cur))
	   (pred (car cur)))
	  (else
	   (or (pred (car cur))
               (let ((nxt (cdr cur)) (nlam (+ lam 1)))
                 (if (eqv? nlam power)
                     (lp nxt nxt (+ power power) 0)
                     (if (eq? nxt tort)
                         (%srfi1-wrong-type-arg "any" 2 ls "proper list")
                         (lp nxt tort power nlam)))))))))

(define (every pred ls . lists)
  (if (null? lists)
      (every1 pred ls)
      (if (null? (cdr lists))
          (let ((b0 (car lists)))
            (let lp ((a ls) (b b0) (ta ls) (tb b0) (ca #f) (cb #f) (power 1) (lam 0))
              (cond ((or (null? a) (null? b)) #t)
                    ((not (pair? a)) (%srfi1-wrong-type-arg "every" 2 ls "proper list"))
                    ((not (pair? b)) (%srfi1-wrong-type-arg "every" 3 b0 "proper list"))
                    ((or (null? (cdr a)) (null? (cdr b)))
                     (pred (car a) (car b)))
                    (else
                     (and (pred (car a) (car b))
                          (let ((na (cdr a)) (nb (cdr b)) (nlam (+ lam 1)))
                            (if (eqv? nlam power)
                                (lp na nb na nb #f #f (+ power power) 0)
                                (let ((nca (or ca (and (pair? na) (eq? na ta))))
                                      (ncb (or cb (and (pair? nb) (eq? nb tb)))))
                                  (if (and nca ncb)
                                      (%srfi1-wrong-type-arg "every" 2 ls "proper list")
                                      (lp na nb ta tb nca ncb power nlam))))))))))
          (let* ((init-ls (cons ls lists))
                 (init-cycs (%srfi1-make-cyc-flags init-ls)))
            (let lp ((lists init-ls) (tls init-ls) (cycs init-cycs) (power 1) (lam 0))
	      (cond ((any1 null? lists)
	             #t)
	            ((any1 null? (map1 cdr lists))
	             (apply pred (map1 car lists)))
	            (else
	             (and (apply pred (map1 car lists))
                          (let ((next-ls (map1 cdr lists)) (nlam (+ lam 1)))
                            (if (eqv? nlam power)
                                (lp next-ls next-ls init-cycs (+ power power) 0)
                                (let ((u (%srfi1-brent-update-cycs next-ls tls cycs)))
                                  (if (cdr u)
                                      (%srfi1-wrong-type-arg "every" 2 ls "proper list")
                                      (lp next-ls tls (car u) power nlam)))))))))))))

(define (every1 pred ls)
  (let lp ((cur ls) (tort ls) (power 1) (lam 0))
    (cond ((null? cur)
	   #t)
	  ((not (pair? cur))
	   (%srfi1-wrong-type-arg "every" 2 ls "proper list"))
	  ((null? (cdr cur))
	   (pred (car cur)))
	  (else
	   (and (pred (car cur))
                (let ((nxt (cdr cur)) (nlam (+ lam 1)))
                  (if (eqv? nlam power)
                      (lp nxt nxt (+ power power) 0)
                      (if (eq? nxt tort)
                          (%srfi1-wrong-type-arg "every" 2 ls "proper list")
                          (lp nxt tort power nlam)))))))))

;;; Association lists

(define alist-cons acons)

(define (alist-delete key alist . rest)
  (let ((k= (if (pair? rest) (car rest) equal?)))
    (let lp ((a alist) (tort alist) (power 1) (lam 0) (rl '()))
      (cond ((null? a)
	     (reverse! rl))
            ((not (pair? a))
             (%srfi1-wrong-type-arg "alist-delete" 2 alist "alist"))
            ((not (pair? (car a)))
             (%srfi1-wrong-type-arg "alist-delete" 2 alist "alist"))
            (else
             (let ((nxt (cdr a)) (nlam (+ lam 1))
                   (nrl (if (k= key (caar a)) rl (cons (car a) rl))))
               (if (eqv? nlam power)
                   (lp nxt nxt (+ power power) 0 nrl)
                   (if (eq? nxt tort)
                       (%srfi1-wrong-type-arg "alist-delete" 2 alist "proper list")
                       (lp nxt tort power nlam nrl)))))))))

(define (alist-delete! key alist . rest)
  (let ((k= (if (pair? rest) (car rest) equal?)))
    (alist-delete key alist k=)))	; XXX:optimize

;;; Set operations on lists

(define (lset<= = . rest)
  (if (null? rest)
    #t
    (let lp ((f (car rest)) (r (cdr rest)))
      (or (null? r)
	  (and (every (lambda (el) (member el (car r) =)) f)
	       (lp (car r) (cdr r)))))))

(define (lset= = . rest)
  (if (null? rest)
    #t
    (let lp ((f (car rest)) (r (cdr rest)))
      (or (null? r)
	  (and (every (lambda (el) (member el (car r) =)) f)
	       (every (lambda (el) (member el f (lambda (x y) (= y x)))) (car r))
	       (lp (car r) (cdr r)))))))

(define (lset-union = . rest)
  (fold (lambda (lst acc)
          (if (null? acc)
              lst
              (fold (lambda (elem res)
                      (if (member elem res (lambda (x y) (= y x)))
                          res
                          (cons elem res)))
                    acc
                    lst)))
        '()
        rest))

(define (lset-intersection = list1 . rest)
  (let lp ((l list1) (tort list1) (power 1) (lam 0) (acc '()))
    (cond ((null? l)
           (reverse! acc))
          ((not (pair? l))
           (%srfi1-wrong-type-arg "lset-intersection" 2 list1 "proper list"))
          (else
           (let ((nxt (cdr l)) (nlam (+ lam 1))
                 (nacc (if (every (lambda (ll) (member (car l) ll =)) rest)
                           (cons (car l) acc)
                           acc)))
             (if (eqv? nlam power)
                 (lp nxt nxt (+ power power) 0 nacc)
                 (if (eq? nxt tort)
                     (%srfi1-wrong-type-arg "lset-intersection" 2 list1 "proper list")
                     (lp nxt tort power nlam nacc))))))))

(define (lset-difference = list1 . rest)
  (if (null? rest)
    list1
    (let lp ((l list1) (tort list1) (power 1) (lam 0) (acc '()))
      (cond ((null? l)
             (reverse! acc))
            ((not (pair? l))
             (%srfi1-wrong-type-arg "lset-difference" 2 list1 "proper list"))
            (else
             (let ((nxt (cdr l)) (nlam (+ lam 1))
                   (nacc (if (any (lambda (ll) (member (car l) ll =)) rest)
                             acc
                             (cons (car l) acc))))
               (if (eqv? nlam power)
                   (lp nxt nxt (+ power power) 0 nacc)
                   (if (eq? nxt tort)
                       (%srfi1-wrong-type-arg "lset-difference" 2 list1 "proper list")
                       (lp nxt tort power nlam nacc)))))))))

;(define (fold kons knil list1 . rest)

(define (lset-xor = . rest)
  (fold (lambda (lst res)
	  (let lp ((l lst) (tort lst) (power 1) (lam 0) (acc '()))
	    (cond ((null? l)
	           (let lp0 ((r res) (rt res) (rp 1) (rl 0) (acc acc))
		     (cond ((null? r)
		            (reverse! acc))
                           ((not (pair? r))
                            (%srfi1-wrong-type-arg "lset-xor" 2 res "proper list"))
                           (else
                            (let ((nr (cdr r)) (nrl (+ rl 1))
                                  (nacc (if (member (car r) lst =) acc (cons (car r) acc))))
                              (if (eqv? nrl rp)
                                  (lp0 nr nr (+ rp rp) 0 nacc)
                                  (if (eq? nr rt)
                                      (%srfi1-wrong-type-arg "lset-xor" 2 res "proper list")
                                      (lp0 nr rt rp nrl nacc))))))))
                  ((not (pair? l))
                   (%srfi1-wrong-type-arg "lset-xor" 2 lst "proper list"))
                  (else
                   (let ((nl (cdr l)) (nlam (+ lam 1))
                         (nacc (if (member (car l) res =) acc (cons (car l) acc))))
                     (if (eqv? nlam power)
                         (lp nl nl (+ power power) 0 nacc)
                         (if (eq? nl tort)
                             (%srfi1-wrong-type-arg "lset-xor" 2 lst "proper list")
                             (lp nl tort power nlam nacc))))))))
	'()
	rest))

(define (lset-diff+intersection = list1 . rest)
  (let lp ((l list1) (tort list1) (power 1) (lam 0) (accd '()) (acci '()))
    (cond ((null? l)
           (values (reverse! accd) (reverse! acci)))
          ((not (pair? l))
           (%srfi1-wrong-type-arg "lset-diff+intersection" 2 list1 "proper list"))
          (else
           (let ((appears (every (lambda (ll) (member (car l) ll =)) rest))
                 (nxt (cdr l)) (nlam (+ lam 1)))
             (let ((nd (if appears accd (cons (car l) accd)))
                   (ni (if appears (cons (car l) acci) acci)))
               (if (eqv? nlam power)
                   (lp nxt nxt (+ power power) 0 nd ni)
                   (if (eq? nxt tort)
                       (%srfi1-wrong-type-arg "lset-diff+intersection" 2 list1 "proper list")
                       (lp nxt tort power nlam nd ni)))))))))


(define (lset-union! = . rest)
  (apply lset-union = rest))		; XXX:optimize

(define (lset-intersection! = list1 . rest)
  (apply lset-intersection = list1 rest)) ; XXX:optimize

(define (lset-xor! = . rest)
  (apply lset-xor = rest))		; XXX:optimize

(define (lset-diff+intersection! = list1 . rest)
  (apply lset-diff+intersection = list1 rest)) ; XXX:optimize

(%register-srfi1-fast-hofs!)

;;; srfi-1.scm ends here
