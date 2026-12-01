def ok(row, placed):
    dist = 1
    while placed is not None:
        if placed[0] == row + dist or placed[0] == row - dist or placed[0] == row: return False
        placed = placed[1]
        dist += 1
    return True
def queens(n):
    def attempt(k, placed):
        if k == n: return 1
        total = 0
        for row in range(n):
            if ok(row, placed): total += attempt(k + 1, (row, placed))
        return total
    return attempt(0, None)
print(queens(10), queens(9), sep="", end="")
