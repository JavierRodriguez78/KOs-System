# ABI de llamadas al sistema de KOs (i386 / Ring 3)

Esta es la ABI para aplicaciones aisladas. No incluye `ApiTable`, las
tablas de punteros heredadas, funciones de drivers ni servicios que
acepten punteros a funciones. El cargador de ELF en Ring 3 se entrega
por separado (#105 y #106).

## Convención de llamada

La puerta `int 0x83` está disponible para CPL 3; las de IRQ, IPI y
planificación interna conservan DPL 0. La entrada vuelve a validar el
nivel, la tarea, CR3 y su pila privilegiada antes de despachar.

- **EAX:** versión en los 16 bits altos, operación en los bajos.
- **EBX, ECX, EDX:** argumentos 0, 1 y 2, respectivamente. Pasar cero
  en los no utilizados. Los argumentos de dirección son virtuales y
  pertenecen a la tarea que llama.
- **EAX al volver:** entero de 32 bits con signo (resultado no negativo
  o error negativo). No se devuelven direcciones del kernel. Se
  conservan EBX, ECX, EDX, EDI, ESI, EBP, la pila y los segmentos de usuario.
- La puerta de interrupción mantiene las IRQ locales enmascaradas en el
  tramo inicial. El dispatcher no expone tablas ni objetos de kernel y
  no utiliza argumentos de usuario como direcciones de ejecución.

## Operaciones

| Versión | Operación | Argumentos | Resultado |
| --- | --- | --- | --- |
| 0 | 0, DISCOVER | 0, 0, 0 | Versión más alta (actualmente 1). Este selector permanece fijo. |
| 1 | 1, GET_ABI_INFO | dirección de escritura, 16, 0 | 0. Copia cuatro `uint32_t` en orden nativo i386: tamaño, versión, límite de copia en bytes y un reservado (cero). |
| 1 | 2, YIELD | 0, 0, 0 | 0. Cede el turno si hay otra tarea lista; vuelve al mismo contexto cuando se reanuda. |
| 1 | 3, CONSOLE_WRITE | handle, dirección de lectura, cantidad | Bytes escritos. Handle 1 si el padre lo concedió, hasta 128 bytes por llamada. |
| 1 | 4, EXIT | código 0–255, 0, 0 | No vuelve a usuario. El padre recoge el código después de liberar los recursos. |
| 1 | 5, PROCESS_INFO | dirección de escritura, 148, 0 | 0. Copia tamaño, PID, ID del hilo padre, UID, GID y CWD (128 bytes, con NUL y resto a cero). |
| 1 | 6, CONSOLE_READ | handle 2, 0, 0 | Un byte de entrada del terminal concedido; -11 si aún no hay datos. |
| 1 | 7, FILE_OPEN | ruta UTF-8 terminada en NUL, modo, 0 | Handle (>2); modos 0 lectura, 1 añadir al final, 2 directorio. |
| 1 | 8, FILE_READ | handle, destino, cantidad | Hasta 256 bytes; 0 al final. El cursor avanza solo tras copiar. |
| 1 | 44, FILE_READ_AT | handle de lectura, petición, 16 | Hasta 4096 bytes sin mover el cursor. Petición de cuatro uint32_t: offset, destino, longitud y tamaño de archivo (cero al entrar, actualizado al salir). Longitud 0 consulta el tamaño. |
| 1 | 9, FILE_WRITE | handle, origen, cantidad | Hasta 256 bytes añadidos al archivo. La primera escritura no vacía puede crearlo. |
| 1 | 10, FILE_CLOSE | handle, 0, 0 | 0. El identificador deja de ser válido. |
| 1 | 11, FILE_LIST | handle, destino, 776 | 1 con una entrada, 0 al final. Dos uint32_t (tamaño del archivo, flags con bit 0 directorio) y 768 bytes de nombre UTF-8 terminado en NUL. |
| 1 | 12, BUILD_PUBLISH | dirección de lectura, tamaño, 0 | Bytes publicados (hasta 2 MiB, `KOS_KCC_USER_IMAGE_MAX`). Solo el compilador integrado tiene la concesión sobre el destino .uelf; el usuario no pasa una ruta. |
| 1 | 24, FILE_MKDIR | ruta UTF-8 terminada en NUL, flags, 0 | 0 al crear el directorio. Solo en FAT32, CPU 0, bajo la raíz del UID del proceso. Flag 1: crear padres y aceptar que el destino ya sea un directorio. Sin ese flag, -17 si existe. |
| 1 | 25, FILE_RENAME | ruta origen UTF-8, ruta destino UTF-8, 0 | 0 al renombrar o mover, sin sustituir una entrada distinta. Ambas rutas deben estar bajo la raíz del UID y no ser la raíz. |
| 1 | 26, FILE_REMOVE | ruta UTF-8, 0, 0 | 0 al eliminar un archivo. Rechaza directorios, aunque estén vacíos, y archivos de solo lectura. |
| 1 | 27, RTC_INFO | destino, 12, 0 | 0. Tamaño de estructura y fecha/hora del RTC en campos numéricos; no cambia el reloj. |
| 1 | 28, MEMORY_INFO | destino, 24, 0 | 0. Tamaño de estructura, tamaño de página, páginas físicas totales/libres y bytes de heap mapeados/en uso. Sin direcciones. |
| 1 | 29, HARDWARE_INFO | destino, 16, 0 | CPUs en línea, número de entradas PCI y bit 0 si se alcanzó el límite del inventario. |
| 1 | 30, PCI_ENTRY | destino, 16, índice | Registro ya inventariado: bus, ranura, función, fabricante, dispositivo, clase, subclase, interfaz y revisión. -2 si el índice no existe. |
| 1 | 31, PROCESS_LIST | destino, 1040, 0 | 0. Hasta 32 procesos Ring 3 activos del mismo UID, incluido el solicitante. Sin hilos del kernel, otros UID, rutas ni punteros. |
| 1 | 32, SLEEP_TICKS | ticks (1–100), 0, 0 | 0 al reanudar; -11 si no puede cambiar de tarea. Cada tick del planificador equivale a 10 ms. |
| 1 | 33, PING_START | IPv4 numérica unicast, 0, 0 | Inicia una sonda no bloqueante si el lanzador concedió diagnóstico ICMP. |
| 1 | 34, PING_POLL | destino, 20, 0 | 0 y resultado propiedad de la tarea (ping o traceroute); -11 mientras esté pendiente. |
| 1 | 35, TRACE_START | IPv4 unicast concedida, método, 0 | Solo el applet traceroute. Sonda no bloqueante: 0 ICMP, 1 UDP, 2 reintentar TTL 1 por UDP una vez. El kernel elige TTL 1–30, puertos y contenido; no concede sockets. |
| 1 | 36, UPTIME | destino o 0, 8 o 0, 0 | Milisegundos desde el arranque; con destino, también los microsegundos (ver [Reloj](#reloj-uptime)). |
| 1 | 46, TOP_PANEL | búfer, bytes, modo | Solo el monitor integrado con terminal concedida. Modo 0: geometría visible y contadores CPU (140 bytes); modo 1: copia de una trama de celdas (80×25, 4000 bytes). No da acceso al framebuffer ni a otras terminales. |
| 1 | 47, TRUSTED_UTC | destino, 24, 0 | 0. UTC y margen solo si la referencia de arranque es fiable; si no, estado específico con hora y margen a cero. [Política UTC](browser-utc.md). |
| 1 | 48, ENTROPY | destino, 1–64, 0 | 0 al copiar todos los bytes de semilla de hardware; error sin copiar si no hay fuente o se agotan los intentos. [Política de entropía](browser-entropy.md). |
| 1 | 92, PROCESS_CONTROL | PID aislado, operación 1–3, 0 | Concesión exacta de ejecutable verificado; propietario o root; 0 petición aceptada. |
| 1 | 93, E1000_STATS | destino, 100, versión de snapshot 1 | Contadores software e1000 redaccionados; sin NIC, flags y contadores a cero. |

Errores: -1 contexto no apto, -2 ruta no encontrada, -5 fallo de E/S,
-9 handle no concedido, inválido o de modo incorrecto, -11 reintentar
(montaje ocupado o entrada vacía), -13 acceso denegado, -14 búfer
inaccesible, -17 destino existente, -21 es un directorio, -22 argumentos inválidos, -28 límite agotado, -36 ruta
sin NUL dentro de 512 bytes, -38 operación desconocida, -93 versión
no soportada y -95 sistema de archivos o CPU no admitidos en el piloto.
Las asignaciones de esta versión no se reinterpretarán.
El contrato se comparte mediante <kos/user_syscall.h>.

## Copias y bloqueo

DISCOVER, GET_ABI_INFO y PROCESS_INFO son síncronas y no bloquean. Las dos consultas copian
con uaccess (#103): la estructura se escribe entera o no se modifica
el destino. YIELD no recibe direcciones ni espera un evento; cualquier
cambio de hilo parte del marco de la llamada, no de una segunda
interrupción.

CONSOLE_WRITE copia primero a un búfer kernel acotado y lo añade a una
captura propia del hijo, de 1024 bytes. No retiene direcciones de usuario
ni llama al terminal desde la interrupción; el padre imprime al recoger
EXIT. Se conservan ASCII imprimible, salto de línea y tabulador; los
demás bytes se sustituyen por `?`. Si no cabe una escritura completa,
no se añade ningún byte. EXIT cambia de hilo y no publica el resultado
hasta que el recolector libera la pila y el espacio.

Los lanzadores de confianza pueden habilitar salida incremental para el hijo.
Se mantiene la misma cola de 1 KiB por proceso: si no cabe una escritura
completa, devuelve -11 sin copiar parte del bloque. El hijo cede CPU y
reintenta. Solo el padre puede vaciar la cola y la presenta fuera del
bloqueo del planificador. Cerrar el terminal interrumpe la entrega; nunca
se redirige el bloque a otra ventana. Los procesos sin esa concesión
conservan la captura de salida anterior y devuelven un error de capacidad
cuando se llena. El flujo incremental deja pasar bytes UTF-8 no ASCII
para la salida, aunque la representación del terminal depende de su
fuente. Los controles de terminal siguen filtrados.

En FILE_LIST, el bit KOS_SC_DIRENT_HIDDEN identifica un fichero oculto
por atributo FAT; los tamaños y formatos de la ABI no cambian.

CONSOLE_READ no toma teclas de la cola global ni recibe punteros.
El padre debe conceder entrada explícitamente y estar esperando al hijo.
Las pulsaciones aceptadas se encolan por hijo y terminal; en el escritorio
también debe coincidir el identificador de la ventana enfocada. La cola
tiene 32 bytes; al llenarse se descartan nuevas pulsaciones. Las teclas
pendientes se descartan al terminar o cancelar el hijo.

Los archivos usan hasta ocho handles por proceso. Los identificadores
son opacos y no se reutilizan en el mismo arranque. Los búferes y las
rutas se copian al kernel; no se conservan direcciones de usuario. El
recolector libera la tabla antes de notificar salida, excepción o
cancelación. No hay herencia implícita de handles. La lista no es una
instantánea si otro programa modifica el directorio, y los handles de
archivos están asociados a rutas, no a inodos estables.

FILE_MKDIR valida y normaliza la ruta antes de escribir. No crea nada en
/home/examples ni bajo otro UID. La opción de padres puede inicializar
el directorio del propio UID, creando el contenedor fijo /home/users
si no existe; no crea otras rutas del sistema. Se permiten como máximo
ocho niveles dentro del directorio privado por llamada. Si FAT32 falla
al crear padres, pueden quedar los que ya estaban creados; no se
sobrescriben archivos.

FILE_RENAME y FILE_REMOVE solo operan en FAT32 desde CPU 0. Validan los
operandos antes de adquirir el bloqueo del montaje y rechazan la raíz
del UID, rutas ajenas, nombres de dispositivo y destinos que terminan
en barra o en los componentes punto y punto-punto. El bloqueo abarca
la verificación del tipo y la mutación. No hay sobrescritura, ni borrado
recursivo, ni traslado de directorios entre padres: FAT32 admite su
renombrado en el mismo padre y el traslado de archivos entre carpetas.
No se garantiza atomicidad ante un corte eléctrico.

El kernel resuelve las rutas desde el directorio copiado al arrancar.
Normaliza separadores y segmentos punto antes de comprobar permisos.
La política por defecto permite lectura/listado en /home/examples, /usr/share/sounds y
lectura, listado y append en /home/users/<UID> del usuario autenticado.
Como excepción, el lanzador de kernel concede a los applets integrados
ls, dir, tree y cat de una sesión con UID 0 lectura/listado en todo el
volumen FAT32 montado. Los ejecutables de usuario y el piloto runuser
no reciben la concesión aunque se ejecuten con UID 0. No amplía permisos
de escritura, de publicación, de dispositivos ni de memoria del kernel.
Tampoco permite escribir en ejemplos o archivos FAT de solo lectura.
Append no trunca y está limitado a 64 KiB por archivo. El operador debe
crear y gestionar las carpetas privadas: FAT32 no tiene ACL, el piloto
no cambia las reglas de los programas heredados de Ring 0 ni administra
la reasignación de UID. No se debe conceder una carpeta de un UID
reciclado sin retirar antes sus datos.

BUILD_PUBLISH valida el ELF32 marcado, copia por bloques antes de escribir
y solo modifica la ruta que el kernel concedió al lanzar el compilador.
Si existe un archivo que no lleva la marca de KCC, la publicación se
deniega. La captura de diagnósticos del compilador conserva los bytes
UTF-8 de las rutas, pero sigue filtrando los controles ASCII.

El backend inicial es FAT32/VFAT en CPU0, como los servicios heredados.
El montaje se adquiere sin dormir; la E/S de disco es síncrona y el
driver ATA puede esperar al dispositivo. FAT16 y la E/S asíncrona
quedan fuera de esta entrega.

## Regresión

```sh
cmake -S . -B /tmp/kos-ring3-syscall -DKOS_RING3_SYSCALL_TEST=ON
cmake --build /tmp/kos-ring3-syscall --target ring3-syscall-test
```

QEMU prueba la puerta real con una tarea CPL 3 y comprueba la consulta
de versión, escritura controlada, errores, preservación de registros y
cesión de turno. También comprueba la denegación desde CPL 0 y los DPL
de las IRQ. El programa de la prueba no se incluye en la imagen normal.

## Gráficos, eventos y audio (#111)

API C para el SDK i386: **<kos/user_media.h>**. Conserva los formatos y
estructuras de <kos/gfx.h> y <kos/audio.h>, pero usa exclusivamente
la puerta de Ring 3, no las funciones de la tabla de Ring 0. No hay
exposición directa del framebuffer, MMIO, buffers DMA ni controles del
mezclador global. La implementación actual de 2D usa superficies copiadas
por el kernel; para 3D con la GPU, ver [Dispositivo 3D](#dispositivo-3d).

| Operación v1 | EBX, ECX, EDX | Resultado |
| --- | --- | --- |
| 13, GFX_OPEN | descriptor, 72, 0 | Handle positivo; creación encolada en el escritorio. |
| 14, GFX_PRESENT | handle, descriptor de superficie, 28 | 0 al publicar un fotograma completo; -11 mientras se abre la ventana o el búfer esté ocupado. |
| 15, GFX_EVENT | handle, destino, 32 | 1 si copió un evento, 0 si no hay. No consume el evento con un destino inválido. |
| 16, GFX_CLOSE | handle, 0, 0 | 0; invalida el handle y el escritorio quita la ventana. |
| 17, AUDIO_OPEN | descriptor, 84, 0 | Handle positivo de reproducción. |
| 18, AUDIO_WRITE | handle, origen PCM, fotogramas | Número de fotogramas aceptados, incluidos 0 si no caben. |
| 19, AUDIO_STATUS | handle, destino, 48 | 0; copia el estado y contadores del flujo. |
| 20, AUDIO_CLOSE | handle, 0, 0 | 0; invalida el handle; el servicio libera el flujo, sin drenar el resto. |
| 45, AUDIO_DRAIN | handle, 0, 0 | Inicia o consulta el drenado, incluso por debajo del umbral. Devuelve 0 al terminar o -110 mientras quede audio. Nunca duerme dentro de la syscall. |
| 105, AUDIO_DEVICE_INFO | index, destino, 84 | Copia inventario PCM de tamaño exacto; sin salida o índice inexistente devuelve -19. Sin punteros de driver ni direcciones DMA. |
| 21, MEDIA_FEATURES | 0, 0, 0 | Bits: 1 escritorio gráfico, 2 salida PCM disponible. En kernels anteriores devuelve -38. |

- Ventanas XRGB8888 de hasta 320 × 240, máximo dos por proceso. Las
  filas están empaquetadas, stride = width × 4, y la longitud debe ser
  stride × height. Se copia cada fila a la superficie trasera; si una
  copia falla, se conserva íntegra la última imagen publicada. Los
  eventos de teclado, ratón, foco y cierre se leen de la cola de la
  ventana propia, no de la entrada global. Si falla la creación asíncrona
  de la ventana, el handle deja de ser válido.
- PCM S16LE mono o estéreo a 44,1 o 48 kHz en la salida predeterminada. Se permiten
  hasta cuatro flujos por proceso y ocho globales; cada cola tiene hasta
  8192 fotogramas y cada escritura acepta hasta 1024. Devuelve copia
  parcial si no hay espacio; conserva y reenvía los fotogramas restantes.
  El flujo empieza al alcanzar su umbral. Para dejar acabar el audio,
  inicia y consulta AUDIO_DRAIN antes de cerrar; cede CPU entre consultas.
- Los handles de ventana y audio se interpretan dentro de su familia y
  se verifican contra el espacio de direcciones que los abrió. No
  se heredan. El recolector invalida los recursos al terminar,
  fallar o cancelar la tarea, antes de reutilizar su espacio. El
  escritorio libera las ventanas en sus siguientes ciclos.
- No se espera por el escritorio ni por el hardware desde estas syscalls.
  Usa YIELD y reintenta cuando proceda. Errores adicionales: -12 sin
  memoria, -19 sin escritorio/dispositivo. -9 indica handle inválido,
  ajeno o cerrado; -14 indica una dirección de usuario inaccesible.
- El piloto se compila con el SDK cruzado i386. Los proyectos KCC
  existentes no cambian: no se añade aún este encabezado ni el runtime
  multimedia de Faro al compilador integrado.

Prueba reproducible con 1 y 4 vCPU, disco desechable y audio grabado
en un WAV por QEMU:

~~~sh
cmake -S . -B /tmp/kos-ring3-media -DKOS_RING3_MEDIA_TEST=ON
cmake --build /tmp/kos-ring3-media --target ring3-media-test
~~~

El fixture compila como ELF32 aislado. QMP verifica el fotograma y
envía una tecla real; la prueba confirma el tono grabado, cuotas,
denegación de handles entre dos procesos y cierre tras salida y excepción.

## Dispositivo 3D

El dispositivo de [`<kos/gfx3d.h>`](gfx3d.md#backends) para procesos aislados.
Lo usa la copia de libgfx3d que kcc-user compila con el programa
(`libgfx3d/user_device.c`); las estructuras están en `libgfx3d/g3d_user.h`.

| Operación v1 | EBX, ECX, EDX | Resultado |
| --- | --- | --- |
| 38, G3D_QUERY | destino, 44, 0 | 0; copia etapa, capacidades, tamaño máximo y nombre del dispositivo. |
| 39, G3D_OPEN | descriptor, 28, 0 | 0; escribe el handle en el descriptor. -19 sin dispositivo 3D listo. |
| 40, G3D_CLOSE | handle, 0, 0 | 0. |
| 41, G3D_CLEAR | handle, flags, color | 0. |
| 42, G3D_DRAW | handle, descriptor, 108 | 0. Hasta 24576 esquinas de triángulo por llamada. |
| 43, G3D_PRESENT | handle, ventana, 0 | 0 si el escritorio muestra el fotograma desde la GPU; 1 si se copió al búfer del programa, que lo presenta con GFX_PRESENT; -11 mientras se abre la ventana. |

- El programa no envía órdenes de la GPU ni direcciones de dispositivo: solo
  vértices, índices, una textura y una matriz. El kernel copia cada
  descriptor y comprueba todos los tamaños, índices y rangos de memoria
  antes de usarlos, aunque libgfx3d ya lo haya hecho.
- Hasta dos contextos por proceso, de 640 × 480 como máximo, y ocho en todo
  el sistema. El tamaño máximo de G3D_QUERY limita el ancho; G3D_OPEN
  también comprueba el límite de altura de 480. Los tamaños superiores a
  320 × 240 usan el ABI de ventana maximizada y sus cuotas de memoria. Un handle ajeno, cerrado o de un dispositivo perdido da -5. El
  recolector los libera al terminar, fallar o cancelar la tarea.
- A diferencia de las demás, CLEAR, DRAW y PRESENT esperan a la GPU, con las
  IRQ locales enmascaradas y los límites de tiempo del controlador.
- En un kernel anterior devuelven -38 y libgfx3d dibuja con la CPU.

## Diagnóstico de red y operaciones administrativas (#112)

| Operación v1 | EBX, ECX, EDX | Resultado |
| --- | --- | --- |
| 22, NET_INFO | destino, 32, 0 | 0 con una instantánea Ethernet/IPv4 local. -95 desde una CPU distinta de CPU0. |
| 23, PROC_CANCEL | PID aislado, 0, 0 | 0 si se solicitó la cancelación, -13 sin concesión, -2 si el objetivo concedido ya no está activo. |

En la consola, **runuser ifconfig** ejecuta el diagnóstico real en Ring 3
y en CPU0, en lugar de cargar el ifconfig heredado. Muestra MAC activa,
IPv4, máscara, puerta de enlace y DNS. Si no hay adaptador, indica su
ausencia; si lo hay pero no tiene IPv4 configurada, lo indica por separado.
No envía paquetes para obtener esta información. La estructura de
<kos/user_net.h> usa flags (bit 0: adaptador, bit 1: IPv4 con dirección),
cuatro enteros IPv4 y seis bytes de MAC activa. En el caso sin adaptador
los campos de red están a cero y los bytes reservados son siempre cero.

**MAC_STATUS** (v1, operación 37: destino, 16, 0) devuelve el tamaño y
dos direcciones Ethernet de seis bytes: activa y original al registrar el
controlador. Solo CPU0 y el applet de fábrica reciben el permiso de lectura.
Devuelve -19 sin adaptador compatible, -13 sin permiso y -14 si no puede
escribir en el destino. No cambia configuración ni expone registros de red.

**IPINFO_REPORT** (v1, operación 49: destino, sizeof(kos_ipinfo_t), 0)
copia el informe que el lanzador de confianza preparó para `ipinfo HOST|IP`
antes de arrancar el applet ([kos/user_ipinfo.h](../include/kos/user_ipinfo.h)).
El lanzador valida el destino y hace él mismo todas las preguntas DNS y las
consultas WHOIS (puerto 43); el proceso no elige ningún nombre ni obtiene un
resolvedor ni TCP. El informe ocupa más que una copia (`uaccess::kMaxCopy`):
el kernel lo copia por partes. Solo el applet
`ipinfo` de fábrica, lanzado con un destino válido, recibe el permiso.
Devuelve -22 con otro tamaño, -13 sin informe y -14 si no puede escribir
en el destino.

El control de procesos aislados no hereda los permisos del monitor
legado. **PROC_CANCEL** requiere una concesión explícita del kernel
para un único PID aislado, en el contexto de una tarea con UID 0. Solo
un lanzador de kernel puede concederla y solo para otro hijo aislado
creado por ese mismo lanzador. No se expresa con argumentos, ficheros ni
manifiestos. El modo normal no concede cancelación, ni siquiera al lanzar
como root. Se comprueba el permiso antes de consultar el objetivo y se
encola la cancelación bajo el bloqueo del planificador; no se puede
cancelar el proceso llamante ni acceder a tareas de Ring 0 por esta ABI.

El monitor existente conserva consulta y cancelación de procesos aislados
según sus permisos (root o mismo UID), sin extender su control de tareas
de kernel al modo aislado. Modificar MAC sigue siendo una operación
privilegiada de consola, con verificación de root también en el servicio de
red. Reinicio, control de hilos, TCP, envío de tramas, operaciones de
drivers y cambios de la configuración de red no se exponen aquí.

~~~sh
cmake -S . -B /tmp/kos-ring3-net
cmake --build /tmp/kos-ring3-net --target ring3-net-test
cmake -S . -B /tmp/kos-ring3-admin -DKOS_RING3_PROCESS_TEST=ON
cmake --build /tmp/kos-ring3-admin --target ring3-process-test
~~~

El diagnóstico se prueba sin NIC y con una e1000 de QEMU confinada a una
red virtual restringida. El probe de procesos verifica la denegación
sin permiso y la cancelación exacta autorizada con 1 y 4 vCPU.

## Consultas de sistema de solo lectura

RTC_INFO y MEMORY_INFO copian un resultado fijo completo al espacio de
usuario; un tamaño incorrecto o un argumento reservado no nulo se
rechazan. El RTC toma dos muestras coherentes con un número acotado de
intentos, devuelve -11 si no puede obtenerlas y no convierte zonas
horarias. La fecha es la del reloj local del equipo, no una prueba de
UTC ni de sincronización de red. MEMORY_INFO devuelve cantidades
agregadas y los contadores de heap se leen juntos sin esperar su
bloqueo; -11 indica que el bloqueo está ocupado. No se exponen punteros,
rangos físicos, registros de E/S ni mapas de memoria.

## Inventario de hardware de usuario

lscpu consulta CPUID en usuario para identificar el procesador y marca
por separado las CPU activas según el kernel. No interpreta las
capacidades anunciadas como extensiones habilitadas por el sistema.
lshw y hardware_info_app usan el inventario PCI de arranque, de hasta 96 entradas, y los
contadores de memoria. Las consultas no tienen parámetros para elegir
un puerto o registro ni vuelven a escanear el bus; no exponen direcciones
BAR, MMIO, imágenes de configuración ni líneas de interrupción.
Desde #335, lshw añade además las vistas de HW_INVENTORY (ver
[hwinfo-lshw.md](hwinfo-lshw.md)); hardware_info_app y lscpu no cambian.

HW_INVENTORY (113, `kos/hw_inventory.h`) es el inventario unificado y
versionado (#333): un registro fijo de 544 bytes por llamada (resumen,
equipo, placa, chasis, memoria, firmware, PCI, discos, volúmenes y
controladoras sin driver), con el origen y el estado de cada dato. Los
números de serie, etiquetas de inventario y UUID solo se copian si el
proceso que llama tiene UID 0 *y* pide `KOS_HW_WANT_IDENTIFIERS`; el kernel
lo decide a partir del proceso, no de la petición. Detalle en
[hwinfo-inventory.md](hwinfo-inventory.md).

## Monitor de procesos de usuario

La copia de PROCESS_LIST se captura bajo el bloqueo del planificador y se
entrega después de soltarlo. El UID se obtiene del contexto del proceso;
no se acepta como argumento. Cada fila contiene PID de usuario, ticks
ejecutados, último CPU, estado y nombre acotado. Ni root obtiene filas
de otro UID por esta llamada, ni el monitor recibe permisos para
parar, cambiar prioridad o terminar otros procesos.

SLEEP_TICKS aparta a la tarea del planificador usando el marco de
interrupción de usuario ya guardado; no hace una espera activa ni
genera una segunda interrupción. top muestrea cada 0,1–1 s; en modo por
lotes se limita a 30 muestras. El modo interactivo dibuja sobre una capa
de su propia terminal que se retira al salir, cancelar o cerrar la pestaña.
Reutiliza la lista del UID actual y los contadores agregados; necesita
dos muestras para estimar CPU a partir de diferencias de ticks.

En #418, /bin/sleep.uelf reutiliza SLEEP_TICKS con tramos de hasta 100
ticks, redondeo y margen de fase para milisegundos positivos (0–60000).
No reintenta E_AGAIN en un bucle activo. El padre permanece bloqueado
en WaitUser hasta la salida o el plazo; una consola en primer plano
puede cancelar con Ctrl+C sin conceder al hijo lectura de entrada.
El comando yield sin ruta cede el turno de la propia shell, mientras
que /bin/yield.uelf llama a YIELD una vez en su propio contexto Ring 3.
No se añaden syscalls ni privilegios para estas utilidades.


## Eco ICMP de usuario

El lanzador concede hasta cuatro inicios al applet ping, no a los ELF
arbitrarios. Una sola transacción global, mínimo 250 ms entre inicios,
plazo máximo de un segundo, tamaño fijo, identificador del kernel y
solo IPv4 unicast. El proceso recoge su propio resultado; al salir se
libera la sonda. No hay sockets raw, puertos, ARP configurable ni espera
activa en el manejador de syscalls. El tráfico de respuesta lo atiende
la ruta habitual de recepción de la NIC.

Traceroute usa el mismo canal de resultado, pero una concesión distinta.
El planificador fija el primer destino y asigna un TTL de 1 a 8, sin
aceptar TTL, puertos ni datos de paquete del usuario. El eco normal
conserva TTL 64 y hasta cuatro intentos.
El lanzador de confianza resuelve, si hace falta, un nombre DNS A antes
de crear el hijo y le pasa la IPv4 numérica; no se añade una llamada DNS
a la ABI. La ventana se alimenta de las respuestas del broker, no de
datos gráficos o geográficos suministrados por el proceso.


## Reloj (UPTIME)

| Operación v1 | EBX, ECX, EDX | Resultado |
| --- | --- | --- |
| 36, UPTIME | destino o 0, 8 o 0, 0 | Milisegundos desde el arranque (31 bits). Con destino, copia además los microsegundos como uint64_t; argumentos incoherentes dan -22 y un destino no válido -14. |

No requiere concesión: cualquier programa aislado puede leer el reloj.
El runtime de kcc-user lo usa para `clock`, `time`, `sleep_ms` y
`kos_uptime_us`.

## Solicitud de ejecución privada (opcode 96, #415)

KOS_SC_EXEC_REQUEST, selector ABI 1, acepta EBX = puntero a
kos_user_exec_request_t, ECX = sizeof(kos_user_exec_request_t), EDX = 0.
El formato es argc (1..15), bytes (1..256), y argv de 256 bytes con
argumentos terminados en NUL ya separados. Cada argumento ocupa como máximo
128 bytes incluyendo su terminador; solo argv[0] no puede ser vacío.
El resto del buffer debe ser cero. No contiene UID, GID ni permisos.

Solo el frontal verificado /bin/run-kcc-user.uelf recibe el permiso de
entregar una petición; los demás procesos obtienen E_ACCESS. Se rechazan
tamaños/formatos incorrectos, direcciones inválidas y una segunda petición.
El kernel copia los datos antes de que termine el proceso. El padre
autorizado los recoge únicamente tras una salida correcta y recolección;
la petición se descarta al cancelar o fallar. El servicio verifica ruta
privada, marca ELF y credenciales de la sesión original antes de crear
el hijo. No es un exec/spawn general ni concede acceso a ejecutables del
sistema.

### Control de procesos (#417)

KOS_SC_PROCESS_CONTROL (92, ABI 1): EBX = PID aislado de 32 bits con bit alto,
ECX = 1 (kill), 2 (suspend), 3 (resume), EDX = 0. No punteros ni credenciales
del usuario. Solo una operación ligada al PID y la imagen ELF32 verificada
por el lanzador interactivo de /bin; el kernel vuelve a comprobar identidad,
propiedad, destino y estado bajo el bloqueo del planificador. Root autorizado
puede administrar otros procesos Ring 3 autenticados, no hilos del kernel.
Retorna OK para petición aceptada, E_AGAIN para estado incompatible,
E_ACCESS para permiso insuficiente, E_NOT_FOUND para ID obsoleto o inexistente,
E_ARGUMENT para selector inválido. El frontend muestra acceso/ausencia
sin distinguirlos. No sustituye PROC_CANCEL (23), que conserva su concesión
estrecha independiente. La suspensión remota se confirma con PROCESS_LIST;
el tiempo de sueño original se conserva al reanudar. Los IDs no se reutilizan
durante el mismo arranque.


### Contadores e1000 (#419)

KOS_SC_E1000_STATS (93, ABI 1) copia kos_e1000_stats_t de 100 bytes a
una dirección de usuario válida. ECX = 100, EDX = 1 (versión del
snapshot). E_ARGUMENT si el tamaño no coincide, E_VERSION si la versión
no coincide, E_ADDRESS si el destino no es escribible, sin copia parcial.
Sin adaptador activo se retorna OK, tamaño/versión y campos restantes
a cero. Flags 1: e1000 activo, 2: enlace arriba (sólo si está activo).
Contadores de 32 bits módulo 2^32, salud/TX bajo bloqueo y RX muestreado
independientemente. No accede a registros MMIO, no reclama descriptores
ni envía tráfico. No contiene punteros, DMA, índices de ring, MAC, IP ni
datos de paquetes. Disponible en cualquier contexto Ring 3 válido.

### Telemetría CPU (#420)

CPU_SAMPLE (94): EBX destino escribible, ECX 440, EDX secuencia (0 =
la más reciente). Copia completa de kos_cpu_sample_t, esquema 1,
con tamaño, versión, secuencia, número de muestras retenidas, ventana,
máscaras de CPUs detectadas/en línea/válidas, datos agregados y deltas
por CPU. No hay punteros, identificadores de tareas, APIC IDs ni contenido
de eventos de entrada. E_AGAIN si no hay muestras, E_NOT_FOUND para una
secuencia fuera del historial, E_ARGUMENT para tamaño incorrecto,
E_ADDRESS para destino no permitido. No altera el planificador.
CPU_RECORD (95): EBX segundos 0..3600, ECX=EDX=0. Solo una petición exacta
del frontend cpustat verificado e iniciado por root en primer plano.
Configura únicamente el plazo de captura serial pasiva (0 detiene);
no cambia prioridad, cuotas ni afinidad. Otros contextos reciben E_ACCESS.

## CPU load worker (opcode 97, #421)

`KOS_SC_CPU_LOAD_STEP` accepts EBX=0 (no work reported) or 1 (one completed
fixed chunk), ECX=EDX=0. Only a verified manifest worker has this kernel-assigned
role. It returns 0 to perform a chunk, positive bounded rest ticks, `E_TIMEOUT`
at its assigned deadline, and `E_ACCESS` to every other process. The worker
uses the normal bounded sleep syscall during rests. It cannot change its duration,
affinity, background mark, credentials, other processes, or CPU quota.

## GPU compute diagnosis (opcode 100, #426)

`KOS_SC_GPU_COMPUTE`, ABI 1, EBX user buffer, ECX exact size, EDX:
1 submits one 24-byte `kos_gpu_compute_request_t`; 2 polls a writable
316-byte `kos_gpu_compute_reply_t`. Neither contains pointers or driver
handles. Submission is permitted once only for the verified installed
gpucompute image and the exact recipe bound by its trusted foreground
launcher. Invalid dimensions, sizes or operations return E_ARGUMENT;
bad user addresses E_ADDRESS; other processes, duplicate submission,
unauthorized recipe, or a consumed result E_ACCESS. E_AGAIN means the
request is queued/running. Results are one-shot and only the owner may
poll them. Renderer processes cannot use the syscall. The scheduler
stores a private value-only mailbox; the trusted waiting parent performs
bounded GPU steps outside the syscall/interrupt and scheduler lock.
No GPU addresses or control of the live model/quotas are exposed.

### Public display metadata (101)

`KOS_SC_DISPLAY_INFO` takes EBX = writable user pointer, ECX = 20 bytes,
EDX = 0. The pointer-free `kos_user_display_info_t` in
`<kos/user_media.h>` contains size, availability, width, height and bpp
as five uint32 values. If no RGB framebuffer is available, all metadata
apart from size is zero. Invalid size/flags or inaccessible destination
fail with the usual ABI errors. No pitch, physical address, framebuffer
mapping, pixel read, window handles or mutation is exposed. The
restricted web renderer does not gain access to this opcode.

### Cursor control (102)

KOS_SC_CURSOR_CONTROL: EBX is a scalar operation (0 query, 1 crosshair,
2 triangle); ECX/EDX must be zero. Query returns 1 or 2 for the
effective GUI cursor, or an availability error. Changes require an
exact one-shot grant from the verified /bin/cursor.uelf launcher,
root credentials, an attached foreground graphical terminal, and
explicit confirmation in the invocation. Invalid operations, foreign
images, unauthorized callers and replay are refused. The restricted
web renderer is denied this operation. No caller receives a pointer,
register, device handle, screen-memory address, or a global drawing
primitive. A hardware crosshair change is unsupported rather than
silently succeeding.

### Read-only mouse metadata and session calibration

- `KOS_SC_MOUSE_INFO` (103): EBX user output, ECX exactly 36 (v1), EDX zero.
  Bounded copy of size, version, device flags, framebuffer/logical dimensions
  and suggested dimensions. Never exports packet contents, coordinates, buttons,
  live counters, hardware addresses or session IDs.
- `KOS_SC_MOUSE_CALIBRATE` (104): EBX operation (2 auto, 3 set), ECX/EDX width/height
  (both zero for auto). Requires a one-shot, exact request from the integrity-verified
  foreground root mousespace executable and the same active login epoch; no raw
  pointers or file access. Applies to the current session, not a persistent profile.
  The renderer denies both operations.

### Session pipe catalog (106)
`KOS_SC_PIPE_CATALOG`: EBX operation (1 list, 2 create, 3 remove), ECX
user pointer, EDX exact size (296-byte zeroed snapshot for list, 40-byte
request for create/remove). Input size is exact; name must be NUL-terminated
and zero-padded. Creation accepts 256..8192 bytes; removal requires zero.
The kernel uses immutable authenticated uid and login epoch, not caller
arguments. No foreign session or raw kernel pipe can be accessed even by
root. Eight fixed reusable slots; existing, missing and full return
-17, -2 and -28. Stale or unauthorized session returns -13. Data-plane
operations are not provided here. Renderer policy denies the syscall.

### Session message queue catalog (107)
`KOS_SC_MQ_CATALOG`: EBX operation (1 list, 2 create, 3 remove), ECX
user pointer, EDX exact size (368-byte zeroed snapshot for list, 44-byte
request for create/remove). Snapshot contains count, logical reserved/max
bytes and at most eight name/limit/count entries. No raw queue IDs, pointers
or foreign metadata. Request has exact size, canonical zero-padded name,
messages and per-message bytes (both zero for removal). Creation validates
1..64 messages, 1..1024 bytes, at most 16384 bytes per queue and 65536
per session. Duplicate, missing, exhausted quota and stale session fail
with -17, -2, -28 and -13 respectively. Authorization comes from the
immutable uid and authenticated login epoch captured for the process. The
renderer is denied. Payload access is not part of this ABI.

### Authenticated queue payload operations (108–109)
`KOS_SC_MQ_SEND` and `KOS_SC_MQ_RECEIVE`: EBX user struct, ECX exact size
(1068/1072), EDX zero. Send includes queue name, recipient PID (zero for
any receiver in the authenticated session) and 1..1024 bytes. No sender
credential can be supplied. Receive is a read/write struct with capacity
1..1024, zero sender/length on input; kernel copies exact bytes, actual
sender PID and length, zeroes unused payload. A too-small or over-limit
message returns -36 without dequeue; empty/full returns -11. An absent
queue returns -2. An invalid/stale/foreign recipient or session is denied.
Only a live isolated PID with the same UID and epoch is eligible. The
scheduler authenticates while holding its lock through queue mutation;
no raw queue pointers, handles, kernel IDs or blocking waits. Session
reset/removal zero and release storage; reaper drops targeted messages
for dead recipients. Both calls denied to web renderer.

### KOs Browser and its renderer (128–131, #171)

The channel between the verified browser and the isolated renderer the
kernel starts for each of its documents
([browser-renderer-ipc.md](browser-renderer-ipc.md), `<kos/web_render_ipc.h>`).
The caller's role decides what each opcode does. Every other process gets
E_ACCESS.

| Opcode | Browser | Renderer |
| --- | --- | --- |
| 128, WEB_IPC_OPEN | 0, 0, 0: a new document; returns its generation (> 0). E_CAPACITY if two browsers already hold the channels | E_ACCESS |
| 129, WEB_IPC_SEND | message, bytes, 0: queued (at most 2 in flight); E_AGAIN when full; E_UNAVAILABLE if the renderer ended | the same, the other way |
| 130, WEB_IPC_RECV | buffer, capacity, 0: returns the message's bytes; E_AGAIN when there is none; E_UNAVAILABLE if the renderer ended | the same; E_CANCELLED once a newer document replaced it |
| 131, WEB_IPC_FRAME | pixels, capacity, info (16 bytes): takes the pending frame; E_AGAIN when there is none | pixels, width << 16 \| height, sequence: hands over one frame (at most 1280 × 800); E_AGAIN while the previous one is still pending |

### Self identity (#434)

`KOS_SC_SELF_IDENTITY` (110): EBX writable destination, ECX exactly 44 bytes, EDX zero. Returns `kos_user_identity_t` (size, UID, GID, bounded NUL-terminated 32-byte account name, zero padding), captured at trusted process launch. No UID argument, lookup of another account, password hash, salt, group membership, or mutable session query. Unauthenticated tasks and restricted renderers are denied; malformed size/reserved argument and invalid address fail. Opcode 5 is unchanged.

### Account administration (111)

KOS_SC_ACCOUNT_ADMIN: EBX points to the exact 104-byte request, ECX=104, EDX=0. Only an integrity-verified foreground adduser/passwd with matching operation and target may submit once. Root-only creation, root reset or current-password verified self-change. Parent applies after successful exit/reaping, checking immutable identity and live session epoch. Secrets are cleared on consumption and discard. Web renderer and private ELF denied.

BIN #436 extends the existing 104-byte account request (ABI 111) with
`KOS_ACCOUNT_SU` and `KOS_ACCOUNT_LOGOUT`. The latter requires both secret
arrays to be empty; SU requires a nonempty target password and an empty
current-password array. Only an integrity-verified session frontend launched
by the authenticated text shell receives the matching grant. The existing
parent completion mailbox applies the request after a successful exit and
live identity/epoch validation. Other callers, including GUI tabs and
private ELFs, receive no session-control grant.
