def suma(a, b):
    return a + b
total = 0
i = 0
while i < 1000000:
    total = suma(total, i)
    i = i + 1
print(total)
