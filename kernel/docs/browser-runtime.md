# Runtime de usuario i386 para el navegador (#157)

Este primer paso es una base para portar bibliotecas a Ring 3, no una
implementación de POSIX ni un runtime para KCC. No cambia el kernel, la red,
las políticas de archivos ni la ABI. La prueba usa exclusivamente un disco
desechable con un fichero local y no conecta una NIC.

## Superficie inicial

- `web_runtime.h`: arena de memoria del documento, alineada a 16 bytes.
  El llamador fija tamaño y almacenamiento; una reserva imposible devuelve
  nulo sin alterar la arena. Al desmontar el documento se descartan sus
  referencias y se reinicia la arena completa, no hay liberaciones individuales.
- Decodificación UTF-8 escalar por tramos de longitud explícita. Rechaza
  continuaciones inválidas, secuencias truncadas o sobrelargas, sustitutos
  UTF-16 y valores fuera de Unicode. No hace normalización ni conversión de IDN.
- Reloj monotónico de 64 bits en microsegundos desde arranque vía
  `KOS_SC_UPTIME`; no es UTC ni sirve para comprobar certificados.
- Lectura acotada de una ruta con permisos ordinarios del proceso,
  propagando el error de la ABI y cerrando el handle. Las operaciones
  que devuelven «reintentar» tienen un número máximo de intentos.
- Se reutilizan las rutinas de cadenas del repositorio y el CRT de Ring 3
  para argumentos y salida. La sonda comprueba aritmética escalar de
  coma flotante; no añade libm. El porte concreto de terceros determinará
  si hacen falta más funciones y un asignador de vida arbitraria.

## Compilación y límites

GNU GCC con soporte i386, GNU binutils (ld y nm), Python 3, mtools y QEMU.
No se incorpora código de terceros ni se redistribuye el toolchain.
La sonda enlaza estáticamente con el CRT y el layout existentes, no con
la libc del host. Se construye dos veces en rutas distintas, se compara
byte a byte y se verifica que no queden símbolos sin resolver.

El cargador de `run-kcc-user` acepta archivos marcados de hasta
`KOS_KCC_USER_IMAGE_MAX` (2 MiB) y un espacio de segmentos mapeados de
`KOS_USER_MEMORY_MAX` (16 MiB menos la pila de 64 KiB y la página de
guarda), según [la ABI](../include/kos/user_syscall.h). No confundir
con los 256 KiB del cargador legado o el presupuesto conservador de esta sonda.
El futuro heap JS debe dejar espacio también para segmentos y buffers
dentro de su ventana de usuario; no puede ocupar por sí solo 16 MiB.
El formato de prueba se marca como `.uelf` para usar la ruta protegida
existente; mantiene todas sus validaciones y no usa un ejecutable Ring 0.

```sh
cmake -S . -B /tmp/kos-web-runtime
cmake --build /tmp/kos-web-runtime --parallel --target iso diskimg
python3 tools/browser_runtime_test.py /tmp/kos-web-runtime/mykernel.iso /tmp/kos-web-runtime/images/kos-seed.img
```

La sonda valida agotamiento y reutilización de la arena, UTF-8 aceptado y
rechazado, reloj creciente, lecturas repetidas (más que el límite de handles),
archivo ausente y cálculo escalar. El caso se ejecuta en el terminal de texto
protegido, con 256 MiB y 1 y 4 vCPU.

Referencia local en base `4e23fd9`, QEMU TCG 8.2.2:
ELF32 reproducible de 9 224 bytes, sin símbolos por resolver. Sonda
aprobada en las dos configuraciones de CPU.
