(define (go n)
  (let loop ((i 0) (acc '()))
    (if (= i n) (length acc) (loop (+ i 1) (cons (string-append "k" (number->string i)) acc)))))
(write (go 1000000))
