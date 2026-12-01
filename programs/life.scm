;;; Conway's Life on an unbounded plane: a gun, and a methuselah.
(import (scheme base) (scheme write) (srfi 69))
(define (key x y) (+ (* (+ x 100000) 1000000) (+ y 100000)))
(define (step cells)
  (define counts (make-hash-table eqv?))
  (hash-table-walk cells
    (lambda (k v)
      (for-each (lambda (d) (hash-table-update!/default counts (+ k d) (lambda (n) (+ n 1)) 0))
                '(-1000001 -1000000 -999999 -1 1 999999 1000000 1000001))))
  (let ((next (make-hash-table eqv?)))
    (hash-table-walk counts
      (lambda (k n) (if (or (= n 3) (and (= n 2) (hash-table-exists? cells k))) (hash-table-set! next k #t))))
    next))
(define (from-rows rows)
  (let ((cells (make-hash-table eqv?)))
    (let loop ((rows rows) (y 0))
      (if (pair? rows)
          (begin
            (do ((x 0 (+ x 1))) ((= x (string-length (car rows))))
              (if (char=? #\# (string-ref (car rows) x)) (hash-table-set! cells (key x y) #t)))
            (loop (cdr rows) (+ y 1)))))
    cells))
(define (run cells n) (if (= n 0) cells (run (step cells) (- n 1))))
(define r-pentomino (from-rows '(".##" "##." ".#.")))
(write (map (lambda (n) (hash-table-size (run r-pentomino n))) '(0 1 2 10 100 200))) (newline)
(define gun (from-rows '("........................#..........." "......................#.#..........."
  "............##......##............##" "...........#...#....##............##"
  "##........#.....#...##.............." "##........#...#.##....#.#..........."
  "..........#.....#.......#..........." "...........#...#...................." "............##......................")))
;; the gun emits one five-cell glider every 30 generations
(write (map (lambda (n) (hash-table-size (run gun n))) '(0 30 60 90))) (newline)
(write (hash-table-size (run r-pentomino 1103))) (newline)
