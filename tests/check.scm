;;; Minimal test harness, loaded before each suite.
(define check-passed 0)
(define check-failed 0)
(define (check-result name expected got)
  (if (equal? expected got)
      (set! check-passed (+ check-passed 1))
      (begin
        (set! check-failed (+ check-failed 1))
        (display "FAIL ") (write name)
        (display " expected ") (write expected)
        (display " got ") (write got) (newline))))
(define-syntax test
  (syntax-rules ()
    ((_ expected expr)
     (check-result 'expr expected
       (guard (e (#t (list 'raised (if (error-object? e) (error-object-message e) e)))) expr)))))
(define-syntax test-error
  (syntax-rules ()
    ((_ expr)
     (check-result '(error expr) 'error (guard (e (#t 'error)) expr 'no-error)))))
(define-syntax test-syntax-error
  (syntax-rules ()
    ((_ datum) (test-error (eval 'datum (interaction-environment))))))
(define (check-report)
  (display check-passed) (display " passed, ") (display check-failed) (display " failed") (newline)
  (exit (if (= check-failed 0) 0 1)))
