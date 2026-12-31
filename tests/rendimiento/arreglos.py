lista = []
i = 0
while i < 2000:
    lista = lista + [i]
    i = i + 1
suma = 0
vuelta = 0
while vuelta < 200:
    for x in lista:
        suma = suma + x
    vuelta = vuelta + 1
j = 0
while j < 2000:
    suma = suma + lista[j]
    j = j + 1
print(suma)
