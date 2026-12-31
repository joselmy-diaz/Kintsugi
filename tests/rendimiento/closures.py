def f(i):
    o = {"n": i, "text": "some text that is long enough " + str(i)}; o["get"] = lambda: o["n"]
    return o["get"]()
i = 0
while i < 300000:
    f(i); i += 1
print(i)
