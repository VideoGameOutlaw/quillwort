def escape(cr, ci):
    x = y = 0.0
    n = 0
    while n != 100 and not x * x + y * y > 4.0:
        x, y = x * x - y * y + cr, 2.0 * x * y + ci
        n += 1
    return n
size, total = 600, 0
for j in range(size):
    for i in range(size): total += escape(3.0 * i / size - 2.0, 2.0 * j / size - 1.0)
print(total, end="")
