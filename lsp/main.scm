;; ============================================================================
;; lsp/main.scm — CLI Entrypoint for Guile Language Server
;; ============================================================================

(use-modules (guile-lsp compat)
             (guile-lsp server))

(define (print-usage)
  (display
"guile-lsp — Language Server Protocol (LSP 3.17) server for GNU Guile, written in Guile

Usage: guile-lsp [OPTIONS]

Options:
  -L, --load-path <dir>   Add module search directory (may be specified multiple times)
  --log-file <path>       Write diagnostic logs to file instead of stderr
  -v, --version           Print version and exit
  -h, --help              Show this help message
"))

(define (absolutize-cli-path p)
  (if (and (string? p) (> (string-length p) 0) (char=? (string-ref p 0) #\/))
      p
      (catch #t
        (lambda () (string-append (getcwd) "/" p))
        (lambda _ p))))

(define (main args)
  (let ((load-paths '())
        (log-file #f))
    (let loop ((xs (cdr args)))
      (when (pair? xs)
        (let ((a (car xs)))
          (cond
            ((or (string=? a "-h") (string=? a "--help"))
             (print-usage)
             (exit 0))
            ((or (string=? a "-v") (string=? a "--version"))
             (display (string-append "guile-lsp " *lsp-version* "\n"))
             (exit 0))
            ((string=? a "--stdio")
             (loop (cdr xs)))
            ((or (string=? a "-L") (string=? a "--load-path"))
             (if (pair? (cdr xs))
                 (begin
                   (set! load-paths (cons (absolutize-cli-path (cadr xs)) load-paths))
                   (loop (cddr xs)))
                 (begin
                   (display (string-append "guile-lsp: missing argument for " a "\n")
                            (current-error-port))
                   (exit 2))))
            ((string=? a "--log-file")
             (if (pair? (cdr xs))
                 (begin
                   (set! log-file (cadr xs))
                   (loop (cddr xs)))
                 (begin
                   (display "guile-lsp: missing argument for --log-file\n"
                            (current-error-port))
                   (exit 2))))
            (else
             (display (string-append "guile-lsp: unknown option: " a "\n")
                      (current-error-port))
             (exit 2))))))
    (run-guile-lsp (reverse load-paths) log-file)))

(main (command-line))
