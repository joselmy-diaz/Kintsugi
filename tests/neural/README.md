# Pruebas de la biblioteca `neural`

`neural_test.pz` (con `kintsugictl test`): el código de las neuronas, los
bloques, añadir y quitar partes, el reloj y los archivos ONNX. `link_test.pz`: la conexión con un programa en marcha. No necesita nada instalado.

Los `.onnx` de aquí **no** los hizo Kintsugi: son de la biblioteca `onnx` de
Python, y `expected.json` es lo que da `onnxruntime` con ellos. `softmax` y
`skip` son redes que no se admiten y tienen que rechazarse con su motivo.

Al revés (lo que guarda Kintsugi, abierto por otros), a mano y en un entorno
aparte: `pip install onnx onnxruntime`, guardar una red con `onnx.save` y
comparar `InferenceSession(...).run` con `neural.run`.
