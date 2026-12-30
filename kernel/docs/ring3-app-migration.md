# Migración de programas incluidos a Ring 3

Objetivo: recuperar las funciones de las aplicaciones de KOs en el arranque
protegido, no volver a habilitar sus binarios Ring 0. La base está en la
[ABI de usuario](user_syscall_abi.md) y el [diseño de Ring 3](ring3.md).
El conjunto de partida es KOS_APPS en CMake, los lanzadores del escritorio y
los ejemplos de disco. Los nombres de comandos no son rutas ni privilegios.

| Lote | Programas | Trabajo pendiente |
| --- | --- | --- |
| Consola básica | echo, pwd, ifconfig | Primer lote: invocación por nombre con código en CPL3; ifconfig es solo consulta. Los .elf legados permanecen bloqueados en modo protegido. |
| Consola y archivos | hello, cat, ls/dir, tree, mkdir, mv, rm, cd, clear | cat, ls/dir, tree, mkdir, mv y rm funcionan por nombre. tree está acotado; la escritura se limita al espacio privado del usuario. mv no sobrescribe y rm no borra directorios. cd, clear y su alias cls son acciones de la shell, no de un hijo. clear y cls limpian solo la pantalla y el historial de la sesión actual. Solo los lectores integrados de una sesión root pueden consultar todo el volumen FAT32; el resto conserva el aislamiento. |
| Información y rendimiento | date, free, lscpu, lshw, hardware_info_app, top, process_monitor_app, memtest, fputest, smpbench | date y free migrados con instantáneas de solo lectura; el lanzador de reloj del escritorio ejecuta date en Ring 3. top y process_monitor_app son monitores Ring 3 de solo lectura para procesos del propio UID, con panel interactivo y modo por lotes. El monitor gráfico integrado conserva su política previa. memtest ejecuta la libc en Ring 3, solo sobre buffers privados. fputest verifica el estado x87 del proceso al dormir y reanudar. smpbench compara conteos en procesos Ring 3, con hasta cuatro CPU. lscpu, lshw y hardware_info_app exponen CPU, memoria e inventario PCI de arranque de solo lectura. |
| Red | ping, traceroute, ss, mac, ipinfo | ping y traceroute usan diagnósticos IPv4 unicast acotados; traceroute admite ICMP y UDP. ipinfo solo lee el informe DNS que preparó su lanzador; no recibe un resolvedor. ss funciona en Ring 3 como diagnóstico: indica que no hay listado TCP/UDP disponible. El simulador sshd se retiró del catálogo; no es un servidor SSH. mac y mac status muestran la MAC activa y la original en Ring 3; los cambios siguen siendo comandos privilegiados de consola. |
| Administración y arranque | init, reboot, shutdown | Conservar el init de confianza del kernel. Migrar servicios externos con permisos explícitos; validar al usuario y el permiso antes de reiniciar o apagar. |
| Herramientas de desarrollo | kcc, ide | El IDE gráfico y el IDE de texto VGA son interfaces de confianza. En modo protegido ejecutan `kcc-user` y los programas `.uelf` en Ring 3, sin cargar el editor legado. |
| Ejemplos de consola | kcursers_demo, hola, adivina, primos, agenda | Compilan con kcc-user. El recuadro ASCII y la entrada pertenecen al terminal activo. Agenda añade contactos únicamente en la carpeta privada. |
| Audio y juegos | audiodemo, playwav, playogg, player, Faro, Ceniza | Los reproductores usan PCM aislado; Music Player también abre desde el menú gráfico. Faro y Ceniza se compilan con kcc-user. El backend GPU permanece en el kernel. |

Revisar los lanzadores del escritorio de cada lote: reloj, explorador,
hardware, IDE, reproductor, monitor de procesos, terminal y top.
Los componentes que ya son parte del escritorio o del kernel no son ELFs
externos; desacoplarlos es otro proyecto. Los programas migrados deben
funcionar en los lanzadores o interfaces que les correspondan, no solo en
una prueba directa del cargador.

## SSH en modo protegido (#209)

No se distribuye `/bin/sshd.elf` en imágenes nuevas. El antiguo simulador
solo añadía una entrada a un registro; no implementaba SSH ni aceptaba
conexiones TCP. En modo protegido el nombre `sshd` devuelve un aviso de
no implementado y no inicia un proceso ni abre un puerto. Las copias del
ELF en discos antiguos siguen bajo el bloqueo normal de Ring 0.

`ring3-sshd-catalog-test` comprueba en QEMU el contenido del disco, el
aviso, el rechazo del ELF anterior y que el registro de sockets no cambia.
`ss` sigue informando que no hay listado TCP/UDP disponible en modo
protegido. Un servidor SSH real sería otro hito; #158 solo cubre TCP cliente.

## Probar top

Abre `top` en la consola de texto o en la terminal gráfica (también desde
el lanzador Top del escritorio). El panel muestra uso por CPU, memoria
física y los procesos Ring 3 de tu UID; se refresca en el mismo sitio sin
llenar ni borrar el historial de la terminal.

- Flechas, Re Pág/Av Pág e Inicio/Fin recorren la lista.
- `F3`, `F4` o `/` filtran por nombre; `Intro` fija el filtro y `Esc` lo borra.
- `F6` alterna CPU, PID, tiempo y nombre; `I` invierte el orden.
- `F1` muestra la ayuda y `q`, `F10` o `Ctrl+C` devuelven el control a la terminal.
- `top -n 2 -d 1` conserva la salida de texto por lotes.

Los controles de señales o prioridades del antiguo monitor no se habilitan
en modo protegido. El panel no enumera procesos de otros UID ni hilos del kernel.

## Probar el lote de archivos

En el arranque protegido, prueba ls -la /home/examples y
cat "/home/examples/LEEME.txt". ls sin ruta usa el directorio actual.
El acceso se limita a /home/examples y al directorio privado del usuario;
cd no otorga permisos sobre la nueva ruta. Los nombres de ficheros de
otros usuarios y de directorios del sistema no se revelan.
La salida larga se puede recorrer con Re Pág / Av Pág tras el comando.
cat, ls y tree solo leen. mkdir crea carpetas únicamente bajo
/home/users/<UID>; mkdir -p puede crear los padres y, si falta, la
carpeta privada de ese UID. tree -L 2 limita la profundidad y -a incluye
entradas ocultas. Si tree alcanza sus límites de profundidad o número de
entradas, lo indica. mv acepta dos rutas exactas del espacio privado:
mueve archivos entre carpetas y permite renombrar un directorio dentro
de su padre, sin sobrescribir. rm solo borra archivos, nunca directorios
ni recursivamente.

Para validar este lote, el target ring3-user-io-test usa discos FAT32
desechables. El runner tools/ring3_runuser_test.py también admite
--fresh-home para comprobar el alta del directorio privado desde una
imagen nueva, o --mutate para probar solo mv, rm y su política de acceso.

## Probar memtest

Ejecuta memtest en la terminal protegida: comprueba memcpy, memset, memchr,
memcmp y las dos direcciones de memmove con solapamiento. Las operaciones
cruzan el límite entre dos páginas privadas del proceso. No examina la RAM
física ni acepta rangos de direcciones. El ELF legado sigue bloqueado.
El target ring3-memtest-test verifica el comportamiento con 1 y 4 CPU.

## Probar fputest

Ejecuta fputest en la terminal protegida. Verifica los ocho registros x87,
la palabra de control y los cuatro modos de redondeo tras suspensiones
del proceso. A diferencia del programa legado, no crea hilos ni acepta
argumentos de duración o afinidad: es una comprobación breve, no una
prueba de carga multinúcleo. El ELF legado sigue bloqueado.
El target ring3-fputest-test prueba esta ruta con 1 y 4 CPU.

## Probar smpbench

Ejecuta smpbench 200000 o smpbench 200000 -t 2 en la terminal protegida.
El coordinador lanza los mismos cálculos en un proceso y luego en varios
procesos aislados con rangos disjuntos, uno por CPU. Comprueba los totales
y que cada proceso termine en la CPU asignada. No comparte memoria
escribible ni concede permisos del usuario a los trabajadores. La medida
es tiempo total en ticks de 10 ms, incluido el arranque; con resultados
por debajo de un tick no se calcula un factor de aceleración.

El límite es de 1000 a 1000000 y de uno a cuatro trabajadores según las
CPU en línea. No dispone de -s ni permite quemar CPU indefinidamente.
Con un trabajador solo hay resultado secuencial. El ELF legado sigue
bloqueado. El target ring3-smpbench-test comprueba ambas configuraciones.

## Probar el informe de hardware

En la terminal protegida, lscpu muestra CPU y hardware_info_app o lshw
añaden memoria e inventario PCI de arranque; lshw sigue con una línea por
vista del inventario de hardware y admite `-s`, `--json` y `--serials`
([hwinfo-lshw.md](hwinfo-lshw.md)). En el escritorio, Hardware
Report abre el mismo comando aislado en una terminal. Hardware Info
sigue siendo la vista integrada del escritorio, no un ELF externo.
El informe no hace un nuevo escaneo, ni muestra direcciones de hardware.
El target ring3-hardware-test lo verifica con 1 y 4 CPU.

## Probar ping

En la terminal protegida: `ping -c 2 10.0.2.2` (pasarela habitual de QEMU),
`ping -c 1 127.0.0.1` o `ping www.google.es`. El lanzador resuelve el
registro DNS A antes de iniciar el applet; una IPv4 literal evita DNS.
Admite 1–4 sondas y muestra el tiempo de ida y vuelta en microsegundos.
Pulsa `q` para detener las sondas. No admite TTL o tamaños personalizados,
ni las opciones ilimitadas del ejecutable antiguo.

## Probar traceroute

Ejecuta `traceroute -m 4 10.0.2.2` o `traceroute www.google.es`.
El lanzador fija la IPv4 de destino (literal o DNS A). El applet aislado
mide hasta 30 saltos; usa ICMP y reintenta desde TTL 1 con UDP cuando
el destino remoto responde en el primer salto. `-I` y `-U` fuerzan un
método. Si la red oculta saltos, se muestran como tiempos agotados.

El escritorio abre un mapamundi con la tabla de saltos. Por defecto
consulta las IP públicas medidas vía DNS a Team Cymru para mostrar su
país de registro y ASN. `--no-geo` mantiene el mapa sin esas consultas.
En modo texto no se abre la ventana ni se consultan ubicaciones.
Los saltos sin ubicación no se inventan. `q` detiene la traza.
No se empaqueta ni se necesita el antiguo `traceroute.elf`.
La prueba QEMU usa una red privada simulada, sin tráfico externo.

## Reiniciar y apagar en modo protegido

Ambas terminales admiten `reboot --confirm` y `shutdown --confirm` para root.
Sin `--confirm` no sucede nada; `--cancel` cancela explícitamente. En el escritorio,
el botón de energía abre un menú con Cancelar como opción inicial. No hay
controles de energía disponibles para una sesión sin autenticar ni para un
usuario sin privilegios.

La interfaz de consola corre como applet aislado, pero solo el kernel, tras
volver a verificar la sesión y la confirmación, puede solicitar la transición.
No se añade una syscall de energía. `ring3-power-test` verifica el reinicio y
apagado reales en invitados QEMU desechables; no certifica hardware físico.

## Criterio por lote

- Arranque PROTECTED y pruebas QEMU con 1 y 4 CPU. Verificar resultado por
  la interfaz habitual, preservando argumentos, rutas, salida y código de
  retorno aplicables; los binarios externos ejecutan en CPL3.
- Un fichero, handle o capacidad ajenos se rechazan. Fallos y cancelaciones
  liberan recursos sin afectar al escritorio ni a otros procesos.
- Los binarios Ring 0 siguen rechazados: ninguna ruta de error invoca el
  cargador legado. Retirar LEGACY solo después de comprobar la paridad de
  los flujos que sí se quieran conservar.

## Probar ss

En la terminal protegida, ejecuta `ss --help` o `ss -tulnp`.
Se admiten las opciones `-t`, `-u`, `-l`, `-n` y `-p`,
juntas o separadas. Mientras no exista una tabla de sockets TCP/UDP de usuario,
`ss` avisa que el listado no está disponible y devuelve 1 (2 para argumentos
inválidos). No confunde un listado no disponible con una tabla vacía.
No consulta la tabla experimental de Ring 0, no abre sockets ni envía tráfico.
`ss.elf` sigue restringido al modo de compatibilidad explícito.

## Probar mac

`mac` y `mac status` muestran la dirección activa y la original que
registró el controlador al arrancar. Si no hay un adaptador compatible,
el comando lo indica. `mac random` y `mac restore` conservan su ruta
de consola con verificación de root en el kernel; no son operaciones Ring 3.
`mac.elf` sigue restringido al modo de compatibilidad explícito.

### Demos gráficas

`gfxtest`, `gfxdemo` (o `gfxdemo 2`) y `cube3d` arrancan ELF32 separados
en modo protegido. `gfxtest pattern` presenta un patrón de prueba;
`gfxtest keys` muestra eventos en el terminal sin escribir en `/home`.
Las demos usan solo el ABI de ventanas por handle: XRGB8888 en filas
compactas, máximos de 320×240 y dos ventanas por proceso. El compositor
se encarga del foco y de liberar ventanas al terminar su propietario.

`cube3d` conserva las opciones y controles habituales dentro de estos
límites. Enlaza el adaptador protegido `libgfx3d/user_device.c`, igual
que `gputri` y `gpuscene`: en modo automático usa VirGL si está listo,
`--software` fuerza CPU y `--hardware` exige un dispositivo 3D válido.
Sin dispositivo, el automático vuelve a CPU y el forzado falla.
El adaptador no admite read-back por cada draw (`--copy`): el modo
automático vuelve a CPU y el forzado falla explícitamente. Si el dispositivo
no lleva el escritorio, la presentación normal copia un frame por vez;
con scanout VirGL usa una superficie del dispositivo.
No se asigna al proceso acceso al framebuffer global, MMIO o DMA.
Los binarios `.elf` clásicos conservan su comportamiento en modo explícito
LEGACY.

`ventana.kcc` y `cubo.kcc` en `/home/examples` compilan y ejecutan mediante
F9 en el IDE gráfico protegido; también se pueden compilar con `kcc-user`
(ver `LEEME.txt`).


### Diagnóstico directo de hardware

En ambas consolas, `hdainfo` y `hdatone` son ejecutables Ring 3 verificados en /bin.
El primero consulta únicamente metadatos PCM; el segundo reproduce un tono limitado,
cancelable, sin modificar el volumen global. El diagnóstico crudo y el stall del
driver quedan internos para pruebas de arranque. `netstats` y `rxsnap`
funcionan en Ring 3 mediante ejecutables verificados de /bin: muestran
contadores software del adaptador e1000, sin registros ni direcciones.
El diagnóstico crudo antiguo de `rxsnap` sólo existe como comando sin ruta
en LEGACY; la ruta /bin/rxsnap.uelf siempre muestra el resumen redaccionado.
No se concede acceso a los registros, el códec ni el DMA, tampoco a root.
Las alternativas habituales incluyen `ifconfig`, `lshw` y `audiodemo play HZ MS`.
