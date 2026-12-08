;; The GNU regression runner reads the printed datum and compares keywords.
(define name (string-append "dir" (string #\\) "file"))
(define key (symbol->keyword (string->symbol name)))
(write key)
(newline)

;; Compare spelling as character codes as well. This check is independent of
;; the symbol escape rules used by the interpreter that runs the tests.
(write (map char->integer (string->list (object->string key))))
(newline)
