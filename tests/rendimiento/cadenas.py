s = ""
iguales = 0
i = 0
while i < 20000:
    s = s + "ab"
    if "x" + str(i) == "x" + str(i):
        iguales = iguales + 1
    i = i + 1
print(iguales, "true" if s == s else "false")
