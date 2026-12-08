;; Review R109: CLI -e module entry point, empty -e, -x extension, and --no-debug
(use-modules (ice-9 popen) (ice-9 rdelim))

(define guile-bin
  (or (getenv "GUILE_REGRESSION_BIN")
      (string-append (dirname (dirname (dirname (car (command-line)))))
                     "/build/guile")))

(define (run-cli cmd-tail)
  (let* ((p (open-input-pipe (string-append "\"" guile-bin "\" " cmd-tail " </dev/null 2>/dev/null")))
         (out (read-delimited "" p))
         (st (close-pipe p)))
    (list (= st 0) (if (eof-object? out) "" out))))

;; Create a temporary script defining module (r109 app) with `main` in isolated cwd
(define tmp-mod (string-append (getcwd) "/guile_r109_mod_" (number->string (getpid)) ".scm"))
(call-with-output-file tmp-mod
  (lambda (p)
    (display "(define-module (r109 app))\n" p)
    (display "(define (main args) (write (cons 'mod-main (cdr args))) (newline))\n" p)))

;; Create a temporary file with custom extension `.r109`
(define tmp-dir (string-append (getcwd) "/guile_r109_dir_" (number->string (getpid))))
(if (not (file-exists? tmp-dir)) (mkdir tmp-dir))
(define tmp-ext-file (string-append tmp-dir "/hello.r109"))
(call-with-output-file tmp-ext-file
  (lambda (p)
    (display "(write 'loaded-custom-ext) (newline)\n" p)))

;; 1. -e "(r109 app)" -s script.scm arg1 arg2 invokes (@@ (r109 app) main)
(define r-mod-entry
  (run-cli (string-append "-q -e '(r109 app)' -s \"" tmp-mod "\" foo bar")))

;; 2. -e "(@ ...)" and -e "(lambda ...)" still work
(define r-lambda-entry
  (run-cli "-q -e '(lambda (a) (write (length (cdr a))) (newline))' -- x y z"))

;; 3. -e "" must fail non-zero cleanly
(define r-empty-entry
  (car (run-cli "-q -e ''")))

;; 4. -x .r109 prepends to %load-extensions and lets primitive-load-path find hello.r109
(define r-ext-load
  (run-cli (string-append "-q -L \"" tmp-dir "\" -x .r109 -c '(primitive-load-path \"hello\")'")))
(define r-ext-missing
  (car (run-cli "-q -x")))

;; 5. --debug --no-debug disables debug mode
(define r-nodebug
  (run-cli "-q --debug --no-debug -c '(write (and (memq (quote debug) (debug-options)) #t)) (newline)'"))

;; Cleanup
(delete-file tmp-mod)
(delete-file tmp-ext-file)
(rmdir tmp-dir)

(write (list r-mod-entry r-lambda-entry r-empty-entry r-ext-load r-ext-missing r-nodebug))
(newline)
