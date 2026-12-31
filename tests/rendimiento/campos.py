p = {"x": 1, "y": 2, "total": 0}
i = 0
while i < 1000000:
    p["total"] = p["total"] + p["x"] + p["y"]
    i = i + 1
print(p["total"])
