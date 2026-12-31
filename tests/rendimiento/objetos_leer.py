p = {"x": 3, "y": 4, "nombre": "punto"}
total = 0
i = 0
while i < 1000000:
    total = total + p["x"] + p["y"]
    i = i + 1
print(total)
