;;; The R7RS-small libraries, as views of (quillwort core).
(define-library (scheme base)
  (import (quillwort core))
  (export * + - ... / < <= = => > >= _ abs and append apply assoc assq assv begin binary-port?
    boolean=? boolean? bytevector bytevector-append bytevector-copy bytevector-copy!
    bytevector-length bytevector-u8-ref bytevector-u8-set! bytevector? caar cadr
    call-with-current-continuation call-with-port call-with-values call/cc car case cdar cddr cdr
    ceiling char->integer char-ready? char<=? char<? char=? char>=? char>? char? close-input-port
    close-output-port close-port complex? cond cond-expand cons current-error-port
    current-input-port current-output-port define define-record-type define-syntax define-values
    denominator do dynamic-wind else eof-object eof-object? eq? equal? eqv? error
    error-object-irritants error-object-message error-object? even? exact exact-integer-sqrt
    exact-integer? exact? expt features file-error? floor floor-quotient floor-remainder floor/
    flush-output-port for-each gcd get-output-bytevector get-output-string guard if include
    include-ci inexact inexact? input-port-open? input-port? integer->char integer? lambda lcm
    length let let* let*-values let-syntax let-values letrec letrec* letrec-syntax list
    list->string list->vector list-copy list-ref list-set! list-tail list? make-bytevector
    make-list make-parameter make-string make-vector map max member memq memv min modulo
    negative? newline not null? number->string number? numerator odd? open-input-bytevector
    open-input-string open-output-bytevector open-output-string or output-port-open?
    output-port? pair? parameterize peek-char peek-u8 positive? procedure? quasiquote quote
    quotient raise raise-continuable rational? rationalize read-bytevector read-bytevector!
    read-char read-error? read-line read-string read-u8 real? remainder reverse round set!
    set-car! set-cdr! square string string->list string->number string->symbol string->utf8
    string->vector string-append string-copy string-copy! string-fill! string-for-each
    string-length string-map string-ref string-set! string<=? string<? string=? string>=?
    string>? string? substring symbol->string symbol=? symbol? syntax-error syntax-rules
    textual-port? truncate truncate-quotient truncate-remainder truncate/ u8-ready? unless
    unquote unquote-splicing utf8->string values vector vector->list vector->string
    vector-append vector-copy vector-copy! vector-fill! vector-for-each vector-length
    vector-map vector-ref vector-set! vector? when with-exception-handler write-bytevector
    write-char write-string write-u8 zero?))
(define-library (scheme case-lambda) (import (quillwort core)) (export case-lambda))
(define-library (scheme char) (import (quillwort core))
  (export char-alphabetic? char-ci<=? char-ci<? char-ci=? char-ci>=? char-ci>? char-downcase
    char-foldcase char-lower-case? char-numeric? char-upcase char-upper-case? char-whitespace?
    digit-value string-ci<=? string-ci<? string-ci=? string-ci>=? string-ci>? string-downcase
    string-foldcase string-upcase))
(define-library (scheme complex) (import (quillwort core))
  (export angle imag-part magnitude make-polar make-rectangular real-part))
(define-library (scheme cxr) (import (quillwort core))
  (export caaar caadr cadar caddr cdaar cdadr cddar cdddr caaaar caaadr caadar caaddr cadaar
    cadadr caddar cadddr cdaaar cdaadr cdadar cdaddr cddaar cddadr cdddar cddddr))
(define-library (scheme eval) (import (quillwort core)) (export environment eval))
(define-library (scheme file) (import (quillwort core))
  (export call-with-input-file call-with-output-file delete-file file-exists?
    open-binary-input-file open-binary-output-file open-input-file open-output-file
    with-input-from-file with-output-to-file))
(define-library (scheme inexact) (import (quillwort core))
  (export acos asin atan cos exp finite? infinite? log nan? sin sqrt tan))
(define-library (scheme lazy) (import (quillwort core))
  (export delay delay-force force make-promise promise?))
(define-library (scheme load) (import (quillwort core)) (export load))
(define-library (scheme process-context) (import (quillwort core))
  (export command-line emergency-exit exit get-environment-variable get-environment-variables))
(define-library (scheme read) (import (quillwort core)) (export read))
(define-library (scheme repl) (import (quillwort core)) (export interaction-environment))
(define-library (scheme time) (import (quillwort core))
  (export current-jiffy current-second jiffies-per-second))
(define-library (scheme write) (import (quillwort core))
  (export display write write-shared write-simple))
(define-library (quillwort base) (import (quillwort core))
  (export receive cons-stream assert call/1cc weak-cons weak-pair? weak-car weak-cdr
    make-ephemeron ephemeron? ephemeron-key ephemeron-value register-finaliser! gc gc-stats
    gc-verify! disassemble time void sort list-sort condition-kind condition-backtrace
    call-with-output-string with-output-to-string bitwise-and bitwise-ior bitwise-xor
    arithmetic-shift equal-hash string-hash exact-rational? exact-nonnegative-integer?
    exact->inexact inexact->exact define-library import))
(define-library (scheme r5rs) (import (quillwort core))
  (export * + - / < <= = > >= abs acos and angle append apply asin assoc assq assv atan begin
    boolean? caar cadr call-with-current-continuation call-with-values car case cdr cddr ceiling
    char? complex? cond cons cos define display do eq? equal? eqv? exact->inexact exact? exp expt
    for-each force delay if inexact->exact integer? lambda length let let* letrec list list->string
    list->vector list-ref list-tail list? log map max member memq memv min modulo newline not null?
    number->string number? or pair? procedure? quasiquote quote quotient rational? read real?
    remainder reverse round set! set-car! set-cdr! sin sqrt string->symbol string-append
    string-length string-ref string? symbol->string symbol? tan truncate values vector vector-ref
    vector-set! vector? write zero?))
