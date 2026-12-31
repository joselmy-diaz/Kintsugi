l = []
for i in range(1000): l.append(i)
t = 0; k = 0
while k < 1000:
    t += len(list(map(lambda x: x + 1, l))); k += 1
print(t)
