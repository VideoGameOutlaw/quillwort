def sieve(n):
    v = [True] * (n + 1)
    c, i = 0, 2
    while i <= n:
        if v[i]:
            j = i * i
            while j <= n: v[j] = False; j += i
            c += 1
        i += 1
    return c
print(sieve(10000000), end="")
