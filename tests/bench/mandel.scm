(define (escape cr ci)
  (let loop ((x 0.0) (y 0.0) (n 0))
    (if (or (= n 100) (> (+ (* x x) (* y y)) 4.0)) n
        (loop (+ (- (* x x) (* y y)) cr) (+ (* 2.0 x y) ci) (+ n 1)))))
(define (run size)
  (do ((j 0 (+ j 1)) (total 0 (do ((i 0 (+ i 1)) (t total (+ t (escape (- (/ (* 3.0 i) size) 2.0) (- (/ (* 2.0 j) size) 1.0))))) ((= i size) t)))) ((= j size) total)))
(write (run 600))
