def total(lista):
    s = 0
    for x in lista:
        s = s + x
    return s
lista = []
i = 0
while i < 1000:
    lista.append(i)
    i = i + 1
t = 0
vuelta = 0
while vuelta < 1000:
    t = t + total(lista)
    vuelta = vuelta + 1
print(t)
