;; ============================================================================
;; guile-lsp/builtins.scm — Guile 1.8 / 2 / 3 & R5RS Builtin Catalog + Live Introspection
;;
;; Entry format: #(builtin name kind signature min-arity max-arity doc)
;;   kind: 'keyword | 'macro | 'function | 'variable
;;   max-arity: integer or #f (variadic)
;; ============================================================================

(define-module (guile-lsp builtins)
  #:use-module (srfi srfi-13)
  #:use-module (guile-lsp compat)
  #:export (make-builtin-info
            builtin-name
            builtin-kind
            builtin-signature
            builtin-min-arity
            builtin-max-arity
            builtin-doc
            lookup-builtin
            builtin-exists?
            all-builtin-entries
            lookup-guile-module-exports
            is-special-form?
            is-guile-core-symbol?))

(define (make-builtin-info name kind sig min-a max-a doc)
  (vector 'builtin name kind sig min-a max-a doc))
(define (builtin-name b) (vector-ref b 1))
(define (builtin-kind b) (vector-ref b 2))
(define (builtin-signature b) (vector-ref b 3))
(define (builtin-min-arity b) (vector-ref b 4))
(define (builtin-max-arity b) (vector-ref b 5))
(define (builtin-doc b) (vector-ref b 6))

(define *special-forms-list*
  '("define" "define*" "define-public" "define*-public" "define-once"
    "define-macro" "defmacro" "define-syntax" "define-syntax-rule"
    "define-module" "use-modules" "use-syntax" "export" "re-export"
    "define-record-type" "define-class" "define-generic" "define-method"
    "define-accessor" "define-condition-type" "define-values"
    "lambda" "lambda*" "case-lambda" "case-lambda*"
    "let" "let*" "letrec" "letrec*" "let-values" "let*-values"
    "let-syntax" "letrec-syntax" "let-optional" "let-optional*" "let-keywords" "let-keywords*"
    "receive" "and-let*" "fluid-let" "with-fluids" "with-fluids*"
    "if" "when" "unless" "cond" "case" "and" "or" "do" "while"
    "begin" "set!" "quote" "quasiquote" "unquote" "unquote-splicing"
    "syntax" "quasisyntax" "unsyntax" "unsyntax-splicing" "syntax-rules" "syntax-case"
    "delay" "force" "match" "match-let" "match-let*" "match-lambda" "match-lambda*"
    "eval-when" "cond-expand" "include" "include-from-path"
    "@" "@@" "else" "=>" "_"))

(define *special-form-table*
  (let ((ht (make-hash-table 128)))
    (for-each (lambda (s) (hash-set! ht s #t)) *special-forms-list*)
    ht))

(define (is-special-form? name)
  (and (hash-ref *special-form-table* name #f) #t))

;; Curated documentation, signatures, and arities for core Guile & R5RS symbols
(define *curated-specs*
  '(;; Special forms & definitions
    ("define" keyword "(define name expr) | (define (name args...) body...)" 2 #f
     "Bind a variable or define a procedure in the current lexical or module scope.")
    ("define*" keyword "(define* (name args... [#:optional ...] [#:key ...] [#:rest r]) body...)" 2 #f
     "Define a procedure with optional, keyword, and rest arguments (ice-9 optargs / Guile core).")
    ("define-public" keyword "(define-public (name args...) body...)" 2 #f
     "Define a variable or procedure and export it from the current module.")
    ("define-macro" keyword "(define-macro (name args...) body...)" 2 #f
     "Define a traditional Lisp-style procedural macro.")
    ("defmacro" keyword "(defmacro name (args...) body...)" 3 #f
     "Define a traditional Lisp-style procedural macro.")
    ("define-syntax" keyword "(define-syntax name transformer)" 2 2
     "Bind a hygienic syntax transformer (`syntax-rules` or `syntax-case`).")
    ("define-syntax-rule" keyword "(define-syntax-rule (name pattern...) template)" 2 2
     "Shorthand for defining a single-rule hygienic macro.")
    ("define-module" keyword "(define-module (mod path...) [#:use-module ...] [#:export ...])" 1 #f
     "Declare a Guile module, its imports, and its exported bindings.")
    ("use-modules" keyword "(use-modules (mod path...) ...)" 1 #f
     "Import exported bindings from one or more Guile modules into the current module.")
    ("export" keyword "(export sym ...)" 0 #f
     "Export one or more bindings from the current module.")
    ("re-export" keyword "(re-export sym ...)" 0 #f
     "Re-export imported bindings from the current module.")
    ("lambda" keyword "(lambda (params...) body...)" 2 #f
     "Create a lexical closure accepting the given formal parameters.")
    ("lambda*" keyword "(lambda* (params... [#:optional ...] [#:key ...]) body...)" 2 #f
     "Create a closure supporting optional and keyword arguments.")
    ("case-lambda" keyword "(case-lambda ((params...) body...) ...)" 1 #f
     "Create a multi-arity procedure dispatching on argument count.")
    ("let" keyword "(let ((var init) ...) body...) | (let loop ((var init) ...) body...)" 2 #f
     "Bind local variables in parallel, or define a tail-recursive named loop.")
    ("let*" keyword "(let* ((var init) ...) body...)" 2 #f
     "Bind local variables sequentially; each initializer can reference earlier bindings.")
    ("letrec" keyword "(letrec ((var init) ...) body...)" 2 #f
     "Bind mutually recursive local variables and procedures.")
    ("letrec*" keyword "(letrec* ((var init) ...) body...)" 2 #f
     "Bind mutually recursive local variables evaluated strictly left-to-right.")
    ("let-values" keyword "(let-values (((v1 v2 ...) producer) ...) body...)" 2 #f
     "Bind multiple return values produced by `values` (SRFI-11).")
    ("receive" keyword "(receive (formals...) expr body...)" 3 #f
     "Bind multiple return values from `expr` to `formals` (SRFI-8 / ice-9 receive).")
    ("if" keyword "(if test consequent [alternate])" 2 3
     "Conditional branch: evaluate consequent if test is not `#f`, otherwise alternate.")
    ("when" keyword "(when test body...)" 2 #f
     "Evaluate body expressions sequentially if test is true (not `#f`).")
    ("unless" keyword "(unless test body...)" 2 #f
     "Evaluate body expressions sequentially if test is `#f`.")
    ("cond" keyword "(cond (test expr...) ... [(else expr...)])" 1 #f
     "Multi-way conditional supporting `(test => proc)` and `else`.")
    ("case" keyword "(case key ((datum...) expr...) ... [(else expr...)])" 2 #f
     "Dispatch on `eqv?` equality of `key` against datum lists.")
    ("and" keyword "(and expr ...)" 0 #f
     "Short-circuiting logical conjunction; returns `#f` or the last value.")
    ("or" keyword "(or expr ...)" 0 #f
     "Short-circuiting logical disjunction; returns first truthy value or `#f`.")
    ("begin" keyword "(begin expr ...)" 0 #f
     "Evaluate expressions sequentially and return the value(s) of the last expression.")
    ("set!" keyword "(set! var expr)" 2 2
     "Mutate an existing lexical or top-level variable binding.")
    ("do" keyword "(do ((var init [step]) ...) (test expr...) body...)" 2 #f
     "Iteration construct with loop variables, step expressions, and termination test.")
    ("while" keyword "(while cond body...)" 1 #f
     "Guile loop construct executing body while cond evaluates to true (`break`/`continue` supported).")
    ("quote" keyword "(quote datum)" 1 1
     "Return `datum` unevaluated as a literal Scheme object.")
    ("quasiquote" keyword "(quasiquote template)" 1 1
     "Build structured data with `,expr` (unquote) and `,@expr` (unquote-splicing).")
    ("match" macro "(match expr (pattern body...) ...)" 2 #f
     "Pattern matching over pairs, lists, vectors, records, and predicates (ice-9 match).")
    ("delay" keyword "(delay expr)" 1 1
     "Create a lazy promise evaluating `expr` on demand via `force`.")
    ("and-let*" macro "(and-let* (claw ...) body...)" 1 #f
     "Short-circuiting sequential `let*` that stops and returns `#f` if any claw is `#f`.")
    ("define-record-type" macro "(define-record-type name (ctor args...) pred (field acc [mod]) ...)" 4 #f
     "Define a disjoint record type with constructor, predicate, accessors, and modifiers (SRFI-9).")

    ;; Equivalence & predicates
    ("eq?" function "(eq? obj1 obj2)" 2 2 "Pointer/identity equality test (O(1)).")
    ("eqv?" function "(eqv? obj1 obj2)" 2 2 "Value equality for numbers, characters, and object identity.")
    ("equal?" function "(equal? obj1 obj2)" 2 2 "Deep structural equality across pairs, vectors, and strings.")
    ("not" function "(not obj)" 1 1 "Return `#t` if `obj` is `#f`, otherwise `#f`.")
    ("boolean?" function "(boolean? obj)" 1 1 "Return `#t` if `obj` is `#t` or `#f`.")
    ("null?" function "(null? obj)" 1 1 "Return `#t` if `obj` is the empty list `'()`.")
    ("pair?" function "(pair? obj)" 1 1 "Return `#t` if `obj` is a cons cell.")
    ("list?" function "(list? obj)" 1 1 "Return `#t` if `obj` is a proper finite list.")
    ("symbol?" function "(symbol? obj)" 1 1 "Return `#t` if `obj` is a symbol.")
    ("keyword?" function "(keyword? obj)" 1 1 "Return `#t` if `obj` is a Guile keyword (`#:foo`).")
    ("number?" function "(number? obj)" 1 1 "Return `#t` if `obj` is any number.")
    ("integer?" function "(integer? obj)" 1 1 "Return `#t` if `obj` is an integer.")
    ("real?" function "(real? obj)" 1 1 "Return `#t` if `obj` is a real number.")
    ("exact?" function "(exact? z)" 1 1 "Return `#t` if `z` is an exact number.")
    ("inexact?" function "(inexact? z)" 1 1 "Return `#t` if `z` is an inexact number.")
    ("char?" function "(char? obj)" 1 1 "Return `#t` if `obj` is a character.")
    ("string?" function "(string? obj)" 1 1 "Return `#t` if `obj` is a string.")
    ("vector?" function "(vector? obj)" 1 1 "Return `#t` if `obj` is a vector.")
    ("procedure?" function "(procedure? obj)" 1 1 "Return `#t` if `obj` is callable.")
    ("eof-object?" function "(eof-object? obj)" 1 1 "Return `#t` if `obj` is the end-of-file object.")
    ("port?" function "(port? obj)" 1 1 "Return `#t` if `obj` is an I/O port.")
    ("hash-table?" function "(hash-table? obj)" 1 1 "Return `#t` if `obj` is a Guile hash table.")

    ;; Lists & Pairs
    ("cons" function "(cons a d)" 2 2 "Allocate a new pair with car `a` and cdr `d`.")
    ("car" function "(car pair)" 1 1 "Return the first element of `pair`.")
    ("cdr" function "(cdr pair)" 1 1 "Return the second element (tail) of `pair`.")
    ("set-car!" function "(set-car! pair obj)" 2 2 "Mutate the car field of `pair`.")
    ("set-cdr!" function "(set-cdr! pair obj)" 2 2 "Mutate the cdr field of `pair`.")
    ("caar" function "(caar pair)" 1 1 "Equivalent to `(car (car pair))`.")
    ("cadr" function "(cadr pair)" 1 1 "Return the second element of a list.")
    ("cdar" function "(cdar pair)" 1 1 "Equivalent to `(cdr (car pair))`.")
    ("cddr" function "(cddr pair)" 1 1 "Return the list after dropping its first two elements.")
    ("caddr" function "(caddr pair)" 1 1 "Return the third element of a list.")
    ("cadddr" function "(cadddr pair)" 1 1 "Return the fourth element of a list.")
    ("list" function "(list obj ...)" 0 #f "Construct a freshly allocated proper list of the arguments.")
    ("length" function "(length lst)" 1 1 "Return the number of elements in proper list `lst`.")
    ("append" function "(append lst ...)" 0 #f "Concatenate lists into a new list.")
    ("append!" function "(append! lst ...)" 0 #f "Destructively concatenate lists.")
    ("reverse" function "(reverse lst)" 1 1 "Return a newly allocated list with elements in reverse order.")
    ("reverse!" function "(reverse! lst [new-tail])" 1 2 "Destructively reverse `lst` in place, optionally appending `new-tail`.")
    ("list-ref" function "(list-ref lst k)" 2 2 "Return the `k`-th (0-indexed) element of `lst`.")
    ("list-tail" function "(list-tail lst k)" 2 2 "Return the sublist of `lst` starting at index `k`.")
    ("memq" function "(memq obj lst)" 2 2 "Find first sublist of `lst` whose car is `eq?` to `obj`.")
    ("memv" function "(memv obj lst)" 2 2 "Find first sublist of `lst` whose car is `eqv?` to `obj`.")
    ("member" function "(member obj lst [=])" 2 3 "Find first sublist of `lst` whose car is `equal?` to `obj`.")
    ("assq" function "(assq key alist)" 2 2 "Look up `key` in association list `alist` using `eq?`.")
    ("assv" function "(assv key alist)" 2 2 "Look up `key` in association list `alist` using `eqv?`.")
    ("assoc" function "(assoc key alist [=])" 2 3 "Look up `key` in association list `alist` using `equal?`.")
    ("assq-ref" function "(assq-ref alist key)" 2 2 "Return the value for `key` in `alist` (via `eq?`) or `#f`.")
    ("assoc-ref" function "(assoc-ref alist key)" 2 2 "Return the value for `key` in `alist` (via `equal?`) or `#f`.")
    ("acons" function "(acons key val alist)" 3 3 "Prepend `(key . val)` to `alist`.")
    ("map" function "(map proc lst1 lst2 ...)" 2 #f "Apply `proc` element-wise across lists and return list of results.")
    ("for-each" function "(for-each proc lst1 lst2 ...)" 2 #f "Apply `proc` element-wise across lists for side effects.")
    ("filter" function "(filter pred lst)" 2 2 "Return a list of elements in `lst` satisfying `pred` (SRFI-1).")
    ("fold" function "(fold kons knil lst1 ...)" 3 #f "Left fold over lists with `(kons elem acc)` (SRFI-1).")
    ("fold-right" function "(fold-right kons knil lst1 ...)" 3 #f "Right fold over lists (SRFI-1).")
    ("any" function "(any pred lst1 ...)" 2 #f "Return first non-`#f` result of applying `pred` to elements (SRFI-1).")
    ("every" function "(every pred lst1 ...)" 2 #f "Return `#f` if any element fails `pred`, else last result (SRFI-1).")
    ("find" function "(find pred lst)" 2 2 "Return first element in `lst` satisfying `pred`, or `#f` (SRFI-1).")
    ("iota" function "(iota count [start [step]])" 1 3 "Generate list of `count` numbers starting at `start` (SRFI-1).")
    ("take" function "(take lst i)" 2 2 "Return the first `i` elements of `lst` (SRFI-1).")
    ("drop" function "(drop lst i)" 2 2 "Return `lst` without its first `i` elements (SRFI-1).")
    ("append-map" function "(append-map proc lst1 ...)" 2 #f "Map `proc` and concatenate resulting lists (SRFI-1).")
    ("delete-duplicates" function "(delete-duplicates lst [=])" 1 2 "Remove duplicate elements from `lst` (SRFI-1).")
    ("sort" function "(sort seq less?)" 2 2 "Return a sorted copy of list or vector `seq` using comparator `less?`.")

    ;; Arithmetic & Numbers
    ("+" function "(+ z ...)" 0 #f "Sum of zero or more numbers.")
    ("-" function "(- z1 z2 ...)" 1 #f "Negate `z1` or subtract `z2 ...` from `z1`.")
    ("*" function "(* z ...)" 0 #f "Product of zero or more numbers.")
    ("/" function "(/ z1 z2 ...)" 1 #f "Reciprocal of `z1` or divide `z1` by `z2 ...`.")
    ("=" function "(= z ...)" 0 #f "Numerical equality comparison.")
    ("<" function "(< x ...)" 0 #f "Strictly increasing numerical comparison.")
    ("<=" function "(<= x ...)" 0 #f "Non-decreasing numerical comparison.")
    (">" function "(> x ...)" 0 #f "Strictly decreasing numerical comparison.")
    (">=" function "(>= x ...)" 0 #f "Non-increasing numerical comparison.")
    ("zero?" function "(zero? z)" 1 1 "Return `#t` if `z` equals 0.")
    ("positive?" function "(positive? x)" 1 1 "Return `#t` if `x > 0`.")
    ("negative?" function "(negative? x)" 1 1 "Return `#t` if `x < 0`.")
    ("even?" function "(even? n)" 1 1 "Return `#t` if integer `n` is even.")
    ("odd?" function "(odd? n)" 1 1 "Return `#t` if integer `n` is odd.")
    ("min" function "(min x1 x2 ...)" 1 #f "Return the minimum of its arguments.")
    ("max" function "(max x1 x2 ...)" 1 #f "Return the maximum of its arguments.")
    ("abs" function "(abs x)" 1 1 "Return the absolute value of `x`.")
    ("quotient" function "(quotient n1 n2)" 2 2 "Integer division truncated toward zero.")
    ("remainder" function "(remainder n1 n2)" 2 2 "Remainder of `n1 / n2` with sign of `n1`.")
    ("modulo" function "(modulo n1 n2)" 2 2 "Modulo `n1 mod n2` with sign of `n2`.")
    ("ash" function "(ash n count)" 2 2 "Arithmetic bit shift left by `count` (or right if negative).")
    ("logand" function "(logand n ...)" 0 #f "Bitwise AND of integers.")
    ("logior" function "(logior n ...)" 0 #f "Bitwise inclusive OR of integers.")
    ("logxor" function "(logxor n ...)" 0 #f "Bitwise exclusive OR of integers.")
    ("lognot" function "(lognot n)" 1 1 "Bitwise NOT of integer `n`.")
    ("number->string" function "(number->string z [radix])" 1 2 "Format number `z` as string in `radix` (default 10).")
    ("string->number" function "(string->number s [radix])" 1 2 "Parse string `s` as a number, or `#f` on failure.")

    ;; Strings & Characters
    ("string-length" function "(string-length s)" 1 1 "Return length of string `s`.")
    ("string-ref" function "(string-ref s k)" 2 2 "Return character at 0-based index `k` in string `s`.")
    ("string-set!" function "(string-set! s k char)" 3 3 "Mutate character at index `k` in string `s`.")
    ("substring" function "(substring s start [end])" 2 3 "Extract substring of `s` from `start` to `end`.")
    ("string-append" function "(string-append s ...)" 0 #f "Concatenate strings into a new string.")
    ("string-copy" function "(string-copy s [start [end]])" 1 3 "Return a mutable copy of string `s`.")
    ("string=?" function "(string=? s1 s2 ...)" 0 #f "Case-sensitive string equality.")
    ("string-ci=?" function "(string-ci=? s1 s2 ...)" 0 #f "Case-insensitive string equality.")
    ("string<?" function "(string<? s1 s2 ...)" 0 #f "Lexicographical string less-than.")
    ("string>?" function "(string>? s1 s2 ...)" 0 #f "Lexicographical string greater-than.")
    ("string->symbol" function "(string->symbol s)" 1 1 "Intern string `s` as a symbol.")
    ("symbol->string" function "(symbol->string sym)" 1 1 "Return the print name of `sym` as a string.")
    ("string->list" function "(string->list s [start [end]])" 1 3 "Convert string `s` to a list of characters.")
    ("list->string" function "(list->string chars)" 1 1 "Convert list of characters to a string.")
    ("string-join" function "(string-join lst [delim [grammar]])" 1 3 "Join list of strings with delimiter (SRFI-13).")
    ("string-split" function "(string-split s char-pred)" 2 2 "Split string `s` on delimiter character or predicate.")
    ("string-index" function "(string-index s char/pred [start [end]])" 2 4 "Find first index matching char/pred in `s`.")
    ("string-rindex" function "(string-rindex s char/pred [start [end]])" 2 4 "Find last index matching char/pred in `s`.")
    ("string-contains" function "(string-contains s1 s2 [start1 [end1]])" 2 6 "Find index of substring `s2` inside `s1`, or `#f` (SRFI-13).")
    ("string-prefix?" function "(string-prefix? prefix s)" 2 6 "Return `#t` if `s` starts with `prefix` (SRFI-13).")
    ("string-suffix?" function "(string-suffix? suffix s)" 2 6 "Return `#t` if `s` ends with `suffix` (SRFI-13).")
    ("string-trim" function "(string-trim s [char/pred])" 1 4 "Trim leading characters from `s` (SRFI-13).")
    ("string-trim-right" function "(string-trim-right s [char/pred])" 1 4 "Trim trailing characters from `s` (SRFI-13).")
    ("string-trim-both" function "(string-trim-both s [char/pred])" 1 4 "Trim leading and trailing characters from `s` (SRFI-13).")
    ("char=?" function "(char=? c1 c2 ...)" 0 #f "Return `#t` if characters are equal.")
    ("char<?" function "(char<? c1 c2 ...)" 0 #f "Return `#t` if characters are strictly increasing.")
    ("char<=?" function "(char<=? c1 c2 ...)" 0 #f "Return `#t` if characters are non-decreasing.")
    ("char->integer" function "(char->integer c)" 1 1 "Return integer codepoint/byte value of character `c`.")
    ("integer->char" function "(integer->char n)" 1 1 "Convert integer `n` to a character.")
    ("char-alphabetic?" function "(char-alphabetic? c)" 1 1 "Return `#t` if `c` is alphabetic.")
    ("char-numeric?" function "(char-numeric? c)" 1 1 "Return `#t` if `c` is a digit.")
    ("char-whitespace?" function "(char-whitespace? c)" 1 1 "Return `#t` if `c` is whitespace.")

    ;; Vectors & Hash tables
    ("vector" function "(vector obj ...)" 0 #f "Construct a vector containing the given elements.")
    ("make-vector" function "(make-vector k [fill])" 1 2 "Allocate a vector of length `k`, optionally initialized to `fill`.")
    ("vector-length" function "(vector-length vec)" 1 1 "Return number of elements in `vec`.")
    ("vector-ref" function "(vector-ref vec k)" 2 2 "Return element at 0-based index `k` in `vec`.")
    ("vector-set!" function "(vector-set! vec k obj)" 3 3 "Store `obj` at index `k` in `vec`.")
    ("vector->list" function "(vector->list vec [start [end]])" 1 3 "Convert vector `vec` to a list.")
    ("list->vector" function "(list->vector lst)" 1 1 "Convert list `lst` to a vector.")
    ("make-hash-table" function "(make-hash-table [size])" 0 1 "Create a new Guile hash table.")
    ("hash-ref" function "(hash-ref table key [dflt])" 2 3 "Look up `key` in `table` using `equal?` hashing.")
    ("hash-set!" function "(hash-set! table key val)" 3 3 "Set `key` to `val` in `table` using `equal?` hashing.")
    ("hash-remove!" function "(hash-remove! table key)" 2 2 "Remove `key` from `table` using `equal?` hashing.")
    ("hashq-ref" function "(hashq-ref table key [dflt])" 2 3 "Look up `key` in `table` using `eq?` hashing.")
    ("hashq-set!" function "(hashq-set! table key val)" 3 3 "Set `key` to `val` in `table` using `eq?` hashing.")
    ("hashq-remove!" function "(hashq-remove! table key)" 2 2 "Remove `key` from `table` using `eq?` hashing.")
    ("hashv-ref" function "(hashv-ref table key [dflt])" 2 3 "Look up `key` in `table` using `eqv?` hashing.")
    ("hashv-set!" function "(hashv-set! table key val)" 3 3 "Set `key` to `val` in `table` using `eqv?` hashing.")
    ("hash-for-each" function "(hash-for-each proc table)" 2 2 "Call `(proc key val)` for every entry in `table`.")
    ("hash-fold" function "(hash-fold proc init table)" 3 3 "Fold `(proc key val acc)` over all entries in `table`.")

    ;; Control, Exceptions & Continuations
    ("apply" function "(apply proc arg1 ... args-list)" 2 #f "Invoke `proc` with arguments ending in list `args-list`.")
    ("values" function "(values obj ...)" 0 #f "Return zero or more values to the current continuation.")
    ("call-with-values" function "(call-with-values producer consumer)" 2 2 "Pass multiple values from `producer` to `consumer`.")
    ("call/cc" function "(call/cc proc)" 1 1 "Call `proc` with the current first-class continuation.")
    ("call-with-current-continuation" function "(call-with-current-continuation proc)" 1 1 "Call `proc` with the current continuation.")
    ("dynamic-wind" function "(dynamic-wind in-guard thunk out-guard)" 3 3 "Execute `thunk` with entry/exit dynamic guards.")
    ("catch" function "(catch key thunk handler [pre-unwind-handler])" 3 4 "Execute `thunk`, catching exceptions matching `key` (`#t` catches all).")
    ("throw" function "(throw key arg ...)" 1 #f "Raise a Guile exception with symbol `key` and arguments.")
    ("error" function "(error [msg arg ...])" 0 #f "Signal a `misc-error` exception with optional message `msg`.")
    ("scm-error" function "(scm-error key subr message args data)" 5 5 "Signal a structured Guile error.")
    ("next-method" function "(next-method [arg ...])" 0 #f "Invoke the next applicable GOOPS method inside `define-method`.")

    ;; I/O, Formatting & OS
    ("display" function "(display obj [port])" 1 2 "Write human-readable representation of `obj` to `port`.")
    ("write" function "(write obj [port])" 1 2 "Write machine-readable representation of `obj` to `port`.")
    ("write-char" function "(write-char char [port])" 1 2 "Write single character `char` to `port`.")
    ("newline" function "(newline [port])" 0 1 "Write a newline character to `port`.")
    ("read" function "(read [port])" 0 1 "Read one Scheme datum from `port`.")
    ("read-char" function "(read-char [port])" 0 1 "Read one character from `port` or return EOF object.")
    ("peek-char" function "(peek-char [port])" 0 1 "Peek next character from `port` without consuming it.")
    ("read-line" function "(read-line [port [handle-delim]])" 0 2 "Read a line from `port` (ice-9 rdelim).")
    ("format" function "(format dest fmt arg ...)" 2 #f "Formatted output (`#f` -> string, `#t` -> stdout, or port) (ice-9 format).")
    ("simple-format" function "(simple-format dest fmt arg ...)" 2 #f "Lightweight built-in formatter (`~a`, `~s`, `~~`, `~%`).")
    ("open-input-file" function "(open-input-file filename [#:encoding ...])" 1 #f "Open file for reading.")
    ("open-output-file" function "(open-output-file filename [#:encoding ...])" 1 #f "Open file for writing.")
    ("close-port" function "(close-port port)" 1 1 "Close an I/O port.")
    ("close-input-port" function "(close-input-port port)" 1 1 "Close an input port.")
    ("close-output-port" function "(close-output-port port)" 1 1 "Close an output port.")
    ("call-with-input-file" function "(call-with-input-file path proc [#:encoding ...])" 2 #f "Open `path` for reading, pass port to `proc`, and close automatically.")
    ("call-with-output-file" function "(call-with-output-file path proc [#:encoding ...])" 2 #f "Open `path` for writing, pass port to `proc`, and close automatically.")
    ("open-input-string" function "(open-input-string str)" 1 1 "Create an input port reading from `str`.")
    ("open-output-string" function "(open-output-string)" 0 0 "Create an in-memory string output port.")
    ("get-output-string" function "(get-output-string port)" 1 1 "Retrieve accumulated string from an output string port.")
    ("current-input-port" function "(current-input-port)" 0 0 "Return current standard input port.")
    ("current-output-port" function "(current-output-port)" 0 0 "Return current standard output port.")
    ("current-error-port" function "(current-error-port)" 0 0 "Return current standard error port.")
    ("force-output" function "(force-output [port])" 0 1 "Flush buffered output on `port`.")
    ("file-exists?" function "(file-exists? path)" 1 1 "Return `#t` if filesystem path exists.")
    ("file-is-directory?" function "(file-is-directory? path)" 1 1 "Return `#t` if path is a directory.")
    ("opendir" function "(opendir dirname)" 1 1 "Open a directory stream for reading entries.")
    ("readdir" function "(readdir dirstream)" 1 1 "Read next filename from directory stream, or EOF.")
    ("closedir" function "(closedir dirstream)" 1 1 "Close a directory stream.")
    ("stat" function "(stat path [exception-on-error?])" 1 2 "Return filesystem metadata vector for `path`.")
    ("getenv" function "(getenv name)" 1 1 "Return value of environment variable `name`, or `#f`.")
    ("getcwd" function "(getcwd)" 0 0 "Return current working directory path.")
    ("command-line" function "(command-line)" 0 0 "Return list of command-line arguments.")
    ("exit" function "(exit [status])" 0 1 "Terminate the Guile process with optional exit status.")
    ("system" function "(system [cmd])" 0 1 "Execute shell command `cmd` and return wait status.")
    ("load" function "(load filename [reader])" 1 2 "Read and evaluate Scheme expressions from `filename`.")
    ("eval" function "(eval expr env)" 2 2 "Evaluate S-expression `expr` in module/environment `env`.")))

(define *builtin-table*
  (let ((ht (make-hash-table 256)))
    (for-each
     (lambda (spec)
       (let ((name (list-ref spec 0))
             (kind (list-ref spec 1))
             (sig  (list-ref spec 2))
             (mina (list-ref spec 3))
             (maxa (list-ref spec 4))
             (doc  (list-ref spec 5)))
         (hash-set! ht name (make-builtin-info name kind sig mina maxa doc))))
     *curated-specs*)
    ht))

(define (collect-interface-symbols! mod ht visited)
  (when (and mod (not (memq mod visited)))
    (let ((vis (cons mod visited)))
      (catch #t
        (lambda ()
          (module-for-each
           (lambda (sym _var) (hash-set! ht (symbol->string sym) #t))
           mod))
        (lambda _ #f))
      (catch #t
        (lambda ()
          (for-each (lambda (u) (collect-interface-symbols! u ht vis))
                    (module-uses mod)))
        (lambda _ #f)))))

(define (find-loaded-module-interface sym-path)
  (catch #t
    (lambda ()
      (if (defined? 'module-submodules)
          ;; Guile 2.x / 3.x: traverse read-only module-submodules hash tables
          (let ((root (resolve-module '() #f)))
            (let loop ((m root) (parts sym-path))
              (cond
                ((not m) #f)
                ((null? parts) (module-public-interface m))
                (else
                 (let ((subs (module-submodules m)))
                   (if subs
                       (loop (hashq-ref subs (car parts) #f) (cdr parts))
                       #f))))))
          ;; Guile 1.8 / guile_cpp: read-only lookup inside (%app modules ...)
          (let ((m (and (defined? 'nested-ref)
                        (defined? 'the-root-module)
                        (nested-ref the-root-module (append '(%app modules) sym-path)))))
            (if (and m (module? m))
                (or (module-public-interface m) m)
                #f))))
    (lambda _ #f)))

;; Live Guile core module introspection so every genuine Guile builtin is recognized
(define *guile-core-symbols*
  (let ((ht (make-hash-table 2048)))
    (for-each (lambda (s) (hash-set! ht s #t)) *special-forms-list*)
    (hash-for-each (lambda (k _v) (hash-set! ht k #t)) *builtin-table*)
    (catch #t
      (lambda ()
        (let ((mod (find-loaded-module-interface '(guile))))
          (when mod
            (collect-interface-symbols! mod ht '()))))
      (lambda _ #f))
    ;; Also include common R5RS / Guile 2/3 & GOOPS additions not always in 1.8 core
    (for-each
     (lambda (s) (hash-set! ht s #t))
     '("caaar" "caadr" "cadar" "cdaar" "cdadr" "cddar" "cdddr"
       "caaaar" "caaadr" "caadar" "caaddr" "cadaar" "cadadr" "caddar"
       "cdaaar" "cdaadr" "cdadar" "cdaddr" "cddaar" "cddadr" "cdddar" "cddddr"
       "1+" "1-" "break" "continue" "unspecified?" "defined?" "next-method"
       "bytevector?" "make-bytevector" "bytevector-length" "bytevector-u8-ref" "bytevector-u8-set!"
       "utf8->string" "string->utf8" "define-syntax-rule" "syntax-rules" "syntax-case"
       "with-input-from-file" "with-output-to-file" "with-input-from-string" "with-output-to-string"
       "with-output-to-port" "with-error-to-port" "call-with-output-string" "call-with-input-string"
       "object->string" "pretty-print" "pk" "dirname" "basename" "mkdir" "rmdir" "delete-file"
       "rename-file" "copy-file" "chmod" "canonicalize-path" "chdir" "getpid" "gettimeofday"
       "get-internal-real-time" "get-internal-run-time" "internal-time-units-per-second"
       "current-time" "localtime" "gmtime" "strftime" "sleep" "usleep"
       "make-regexp" "regexp-exec" "regexp-match?" "match:substring" "match:start" "match:end"
       "string-match" "regexp-substitute" "regexp-substitute/global"
       "make-fluid" "fluid-ref" "fluid-set!" "make-parameter" "parameterize"
       "make-struct" "make-vtable" "struct-ref" "struct-set!" "struct?"
       "make-weak-key-hash-table" "make-weak-value-hash-table" "hash-clear!" "hash-count"
       "resolve-module" "resolve-interface" "current-module" "module-ref" "module-defined?"
       "module-for-each" "module-use!" "%load-path" "add-to-load-path"
       "gc" "gc-stats" "version" "effective-version"))
    ht))

(define (is-guile-core-symbol? name)
  (and (hash-ref *guile-core-symbols* name #f) #t))

(define (lookup-builtin name)
  (let ((found (hash-ref *builtin-table* name #f)))
    (if found
        found
        (if (hash-ref *guile-core-symbols* name #f)
            (make-builtin-info
             name
             (if (is-special-form? name) 'keyword 'function)
             (string-append "(" name " ...)")
             0 #f
             "Guile built-in binding.")
            #f))))

(define (builtin-exists? name)
  (or (and (hash-ref *builtin-table* name #f) #t)
      (and (hash-ref *guile-core-symbols* name #f) #t)))

(define (all-builtin-entries)
  (hash-fold (lambda (_k v acc) (cons v acc)) '() *builtin-table*))

;; Cache of standard Guile module exports introspected directly from the live runtime
(define *module-export-cache* (make-hash-table 64))

(define (lookup-guile-module-exports mod-parts)
  ;; mod-parts is a list of strings e.g. '("srfi" "srfi-1")
  ;; Security: NEVER dynamically load or evaluate any module on disk (no resolve-interface!).
  ;; Only inspect modules already loaded in memory; unloaded .scm modules are resolved statically
  ;; by workspace.scm via AST analysis (analyze-guile-document).
  (if (not (and (pair? mod-parts)
                (let loop ((xs mod-parts))
                  (or (null? xs) (and (string? (car xs)) (loop (cdr xs)))))))
      #f
      (let ((key (string-join mod-parts " ")))
        (let ((cached (hash-ref *module-export-cache* key 'miss)))
          (if (not (eq? cached 'miss))
              cached
              (let ((syms (catch #t
                            (lambda ()
                              (let* ((sym-path (map string->symbol mod-parts))
                                     (iface (find-loaded-module-interface sym-path)))
                                (if iface
                                    (let ((ht (make-hash-table 64)))
                                      (collect-interface-symbols! iface ht '())
                                      (hash-fold (lambda (k _v acc) (cons k acc)) '() ht))
                                    #f)))
                            (lambda _ #f))))
                (hash-set! *module-export-cache* key syms)
                syms))))))
