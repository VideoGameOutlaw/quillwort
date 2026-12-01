(define (ok? row dist placed)
  (or (null? placed)
      (and (not (= (car placed) (+ row dist))) (not (= (car placed) (- row dist))) (not (= (car placed) row))
           (ok? row (+ dist 1) (cdr placed)))))
(define (queens n)
  (let try ((k 0) (placed '()))
    (if (= k n) 1
        (let loop ((row 0) (total 0))
          (if (= row n) total
              (loop (+ row 1) (if (ok? row 1 placed) (+ total (try (+ k 1) (cons row placed))) total)))))))
(write (queens 10))
(write (queens 9))
