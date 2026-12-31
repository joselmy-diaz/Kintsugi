total = 0
i = 0
p = None
while i < 200000:
    p = {"x": i, "y": i * 2, "nombre": "punto"}
    total = total + i
    i = i + 1
print(total)
