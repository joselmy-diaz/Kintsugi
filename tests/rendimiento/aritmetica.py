x = 0
pares = 0
i = 0
while i < 1000000:
    x = x + i * 0.5 - i / 4
    if i % 2 == 0:
        pares = pares + 1
    i = i + 1
print("true" if x == 124999875000 else "false", pares)
