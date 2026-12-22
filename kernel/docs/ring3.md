# KOs x86-32: contrato de aislamiento de programas (Ring 3)

Estado: diseño de [#98](https://github.com/JavierRodriguez78/KOs-System/issues/98).
No implementa ni certifica el aislamiento. Inventario revisado en main, 10f80b3.
Este contrato separa el primer ELF aislado (#106) de la migración de aplicaciones y del cambio de modo por defecto (#113).

## Qué hay hoy

- [Paging y AddressSpace](../src/memory/paging.cpp): el arranque mapea por identidad
  los primeros 64 MiB, incluida la página cero. Cada programa tiene su propio
  directorio, con tablas privadas en [0x01000000, 0x02000000) y una copia de la
  primera tabla. Las tablas compartidas, las ventanas de dispositivo y los alias
  físicos siguen siendo parte del entorno de kernel. Cambiar CR3 no cambia el CPL.
- [Cargador ELF](../src/lib/elfloader.cpp): crea un espacio, cambia CR3, mapea los
  segmentos y llama al punto de entrada como función en Ring 0. Los bits User de
  las páginas de programa no hacen que esa llamada se ejecute en Ring 3.
- [GDT](../arch/x86/memory/gdt.cpp), [IDT](../arch/x86/hardware/interrupts/interrupt_manager.cpp)
  y [planificador](../src/process/scheduler.cpp): el camino actual tiene selectores
  de kernel y cambios de contexto con CR3 y x87. No es el camino usuario→kernel
  con TSS por CPU y pila de kernel protegida que requiere este contrato.
- La página privada [ApiTable](../src/lib/sysapi.cpp) en 0x0007F000 mezcla punteros
  a funciones de kernel con argv, línea de comandos y CWD. Su PTE privado se marca
  User a pesar de que el acceso efectivo depende también del PDE. La nueva ruta
  no reutiliza ni el dato ni el mapeo de esa página.
- La [tabla de compatibilidad](../src/lib/syscall_table_init.cpp) en 0x00100000 y
  sus [stubs](../src/lib/syscall_app_stubs.cpp) son llamadas mediante punteros,
  no una puerta que valide entradas de usuario. Punteros a buffers de kernel,
  interfaces de hilos, callbacks y estructuras internas tampoco son ABI nueva.
  Los módulos, controladores e hilos del propio kernel quedan fuera del ABI de usuario.

## Layout y reglas comprobables

| Región | Contrato del primer piloto |
| --- | --- |
| Página cero | No presente en el directorio aislado; ningún ELF la puede mapear. |
| 0x0007F000 | Sin ApiTable en el espacio aislado. No copiar argumentos desde el formato legado. |
| 0x00100000 y resto del kernel | Supervisor; tablas antiguas nunca mapeadas como datos de usuario. |
| 0x01000000–0x01FFFFFF | Único intervalo de usuario inicial. Segmentos ELF y stack privados; sin huecos mapeados por comodidad. |
| Parte alta de ese intervalo | Pila de usuario descendente; reservar 64 KiB al final y una página de guarda no presente justo debajo. Rechazar segmentos que invadan la reserva; 0x02000000 es límite exclusivo, no una página de usuario. |
| Heap, pilas de kernel, tablas, alias físicos, MMIO y DMA | Supervisor o ausentes. Ningún alias de un frame privilegiado es accesible desde usuario. Una página de programa no se comparte con otro proceso. |

1. #99: exigir Present y U/S a ambos niveles solo para páginas de usuario; aplicar
   los permisos de escritura al PTE, activar CR0.WP y revisar las escrituras de
   depuración de la ruta heredada antes de activar WP globalmente. Verificar los
   alias de frames (incluida la identidad baja) y las ventanas de framebuffer,
   LAPIC/IOAPIC y controladores PCI. No propagar U/S a mapeos compartidos.
2. #100–#102: selectores Ring 3 y TSS por CPU, pila de entrada de kernel por hilo
   con guarda, sin acceso directo a puertos de E/S (IOPL 0 y TSS sin permisos).
   El kernel construye el contexto inicial y valida el de retorno; las excepciones
   de usuario terminan solo su proceso. La liberación se realiza fuera de la pila
   activa. El controlador de IRQ no recibe punteros de usuario.
3. #103–#104: ABI versionada, una puerta explícita y un error estable para una
   llamada desconocida. Tratar argumentos, tamaños y punteros como datos no
   confiables: impedir desbordamientos, comprobar cada página y sus permisos,
   copiar con límites y no retener punteros a usuario en tareas asíncronas.
4. #105: solo ELF32 little-endian, EM_386, ET_EXEC estático para esta ABI. Validar
   límites de tabla y archivo, tamaños, alineación, solapamiento incluso a nivel
   de página, reserva de pila y entrada dentro de un segmento ejecutable. Rechazar
   intérprete, carga dinámica y PIE; no reintentar como Ring 0. Inicializar BSS
   a cero, tratar segmentos de solo lectura como tales y liberar todos los frames
   en caso de error. El arranque del programa recibe argv copiado a su pila, nunca
   punteros de kernel.
5. Declarar el modo de ejecución fuera de la extensión del archivo: piloto
   aislado seleccionado explícitamente; compatibilidad Ring 0 solo para software
   confiable por un punto explícito y autorizado, nunca como fallback. Hasta la
   migración los puntos existentes son de compatibilidad, no están aislados.
6. No prometer NX ni W^X de hardware en el perfil inicial de paginación x86-32
   sin NX. Rechazar segmentos ELF W+X es política del cargador, no impide que una
   CPU sin NX ejecute memoria de datos. No hay paso directo de dispositivos ni
   garantías de IOMMU en este hito.

## Entradas a revisar

| Entrada | Estado actual | Migración / criterio |
| --- | --- | --- |
| Consola directa | [shell.cpp](../src/console/shell.cpp) resuelve ELF y llama al cargador Ring 0. Los internos son otra ruta. | #106 permite invocar el piloto; #113 aplica la política por defecto. Los internos siguen siendo de kernel y no ejecutan ELF implícitamente. |
| Terminal gráfico | [threaded_shell.cpp](../src/console/threaded_shell.cpp) ejecuta ELF en el hilo del terminal. | #108/#109: proceso hijo y handles de consola propios; preservar argumentos y comportamiento del terminal, sin heredar punteros. #113: verificar el mismo criterio de modo que en texto. |
| IDE gráfico y variante ELF | [ide_component.cpp](../src/ui/ide_component.cpp) usa RunCommand para compilar; F9 compila cuando hace falta y encola el binario en ThreadedShell mediante QueueProgram, con el CWD del proyecto. El [IDE ELF](../application/ide.c) usa kos_run. | #110: distinguir el modo del compilador del modo del binario generado. Conservar F5/F9, CWD, recuperación de errores y rutas VFAT; denegar un ELF incompatible sin fallback. |
| Explorador | [OpenEntry](../src/ui/system_components.cpp) navega, abre archivos editables/proyectos en IDE, ejecuta .uelf y los programas incluidos de /bin por su nombre de comando, o indica que no hay visor; no carga ELF directamente. | #110/#113: abrir un proyecto no habilita ejecución privilegiada. Si se añade apertura directa de ELF, debe pasar por la política común. |
| Arranque / init | [service.cpp](../src/application/init/service.cpp) puede lanzar un ELF de servicio por el cargador. | #108/#113: modo explícito de cada servicio. Un fallo de validación no reinicia el servicio con más privilegios. |
| API heredada y procesos | [sys_exec, RunCommand y ApiTable](../src/lib/sysapi.cpp), y [SpawnProcess](../src/process/thread_manager.cpp), llegan a LoadAndExecute. | #104/#108: una entrada mediada con identidad, modo y permisos decididos en kernel. Las llamadas anidadas no heredan ni ganan privilegios Ring 0. |
| Lanzadores de escritorio | [Entradas .desktop](desktop_apps.md) y ejecutables asociados son selección de lanzamiento, no credenciales. | #113: un icono o extensión no decide el modo ni concede permisos extra. |

## Handles, capacidades y entregas

- **Piloto (#106):** un ELF estático con CRT mínimo, argv, escritura por un
  handle de consola heredado expresamente y salida con código. Arrancar
  explícitamente en CPL 3; comprobar que vuelve a la consola, sin red, archivos,
  GUI, DMA ni ejecución automática por init. #99/#100 preceden al cambio de
  contexto #101; #102 contiene fallos; #103 protege las copias; #104/#105
  convergen en #106.
- **Migración (#107–#112):** handles numéricos opacos que solo identifican
  objetos en el proceso titular; cada entrada incluye tipo, derechos y vida útil.
  Transferencia/herencia explícita y verificada por kernel, cierre idempotente
  en la limpieza interna y rechazo del handle obsoleto o de otro proceso.
  #108/#109 definen árbol de procesos, CWD y derechos de consola/archivos
  (coordinar con [VFAT](vfat.md)); #111 media ventanas/eventos/audio;
  #112 separa diagnóstico de administración de red. Framebuffer, MMIO,
  comandos GPU, DMA y administración de hardware quedan bajo el kernel.
- **Puerta final (#113):** pruebas QEMU con 1 y 4 CPU una vez completada #107.
  Observar CPL 3, páginas supervisor no accesibles, aislamiento entre dos
  procesos, contención de fallos, recuperación de frames y regresión de
  interrupciones/x87. Matriz de entradas: binario válido, no compatible y
  modo legado no permitido. Verificar que ningún rechazo desemboca en Ring 0.
  Una página de prueba cooperativa no sustituye la comprobación de permisos
  efectivos de PDE/PTE ni la revisión de los alias del kernel.

## Estado de #99: directorios de usuario preparados en kernel

- CreateUser deja ausentes la página cero, ApiTable y la ventana privada hasta
  asignar páginas. Las tablas compartidas siguen siendo supervisor; sus
  actualizaciones nunca propagan el bit User del PDE a un directorio aislado.
  La tabla fija de 1 MiB conserva su dirección solo para compatibilidad,
  inaccesible desde CPL 3.
- MapUserPages reserva páginas propias inicialmente a cero, con permisos
  explícitos y sin aceptar un frame suministrado por el llamante. Rechaza
  solapamientos, rangos fuera de la ventana privada y asignaciones por encima
  de los recursos disponibles. Un fallo libera únicamente páginas o tablas
  de esa operación. El cargador futuro reservará los huecos de pila y guarda
  descritos arriba. InitializeUserPage permite rellenar una página de un
  espacio provisional a través de su alias supervisor sin abrir su PTE a
  escritura. Estas APIs exigen una referencia exclusiva mientras se prepara
  el directorio, antes de entregarlo al planificador de #101.
- Las tablas de páginas salen del pool de RAM baja de PMM (por debajo de
  16 MiB) y se editan por el mapeo identidad. Las páginas de un programa
  salen de cualquier parte de la memoria, sobre todo por encima de los
  64 MiB del mapeo identidad: el kernel las borra y las rellena a través
  de una página propia en 0x15800000 que se remapea en cada uso, con el
  bloqueo de paginación tomado. Así un programa puede ocupar toda su
  ventana de 16 MiB aunque haya un espacio legado activo. El tamaño virtual
  no garantiza esa memoria física. No se amplía el soporte de mapas de
  firmware.
- CR0.WP se activa después de inicializar la tabla de llamadas fija y antes
  de iniciar los AP. Se retiraron escrituras de diagnóstico del cargador que
  asumían que un segmento de solo lectura era escribible por el supervisor.
- Prueba: configurar con `cmake -S . -B build-ring3 -DKOS_RING3_PAGING_TEST=ON`
  y ejecutar `cmake --build build-ring3 --target ring3-paging-test`. El
  comprobador usa QEMU con 1 y 4 vCPU, sin disco persistente. Verifica
  permisos PDE/PTE, propagación supervisor, aislamiento de frames,
  rollback tras fallos de asignación, liberación y arranque del kernel.
  No entra en Ring 3 ni certifica hardware físico.

## Estado de #100: selectores y pila de entrada de cada CPU

La GDT mantiene los selectores de código y datos de kernel y los hace planos
en la tabla activa del SMP. Añade CS/DS de usuario (0x23/0x2B), conserva GS
por CPU y reserva un descriptor TSS32 independiente para cada CPU. El BSP y
cada AP cargan TR antes de admitir el uso del procesador. El TSS solo sirve
para seleccionar SS0/ESP0; no se usa el cambio de tarea por hardware. El
offset del mapa de E/S cae fuera del límite del TSS: con IOPL 0 no se
conceden permisos de acceso a puertos.

El hilo que vaya a retornar a CPL 3 debe preparar su pila privilegiada antes
de hacerse ejecutable. Cada hilo que opta tiene 16 KiB supervisor y una
página no presente debajo. Se usa una ventana dedicada desde 0xD7800000,
entre el heap y las ventanas MMIO documentadas. El planificador actualiza
ESP0 en la CPU local con IRQs desactivadas y limpia el valor para hilos de
kernel o cuando no hay un hilo activo. La liberación queda ligada al ciclo
de vida del hilo, después de que ya no se esté ejecutando en su pila. Un hilo
sin pila preparada no es apto para retornar a usuario (#101).

Prueba: configurar con `cmake -S . -B build-tss -DKOS_RING3_TSS_TEST=ON`
y ejecutar `cmake --build build-tss --target ring3-tss-test`. Cada CPU
comprueba GDTR/TR, el descriptor ocupado y el límite de E/S. En la ISO de
prueba hace una entrada controlada desde CPL 3 para dos pilas distintas:
el frame de hardware de cinco palabras debe quedar en la dirección exacta
dada por ESP0, con CS/SS de usuario e IOPL 0. Se comprueban las guardas y el
arranque completo con 1 y 4 vCPU. La puerta de prueba no se compila en una
ISO normal. El soporte de imágenes ELF y el retorno general del planificador
siguen reservados a las entregas posteriores.


## Estado de #101: primer cambio de contexto de usuario

El marco i386 siempre tiene vector y código de error (cero sintético cuando
la CPU no lo aporta). Solo los marcos procedentes de CPL 3 tienen ESP y SS de
usuario. El stub conserva los segmentos y registros originales, restablece
los segmentos planos del kernel y su GS por CPU, y limpia DF antes del
código C/C++. El planificador guarda ESP/SS solo cuando los empujó la CPU y
reconstruye el marco de retorno en la pila privilegiada de ese hilo,
nunca en su pila de usuario. Para Ring 0 conserva el retorno corto. El
cambio de CR3 sigue haciéndose inmediatamente antes de usar la pila destino.

CreateUserTask es una entrada interna, no una API de aplicaciones. Solo
aceptaba una CPU en el primer corte; sigue exigiendo un directorio aislado,
inactivo y de referencia exclusiva (véase #107 para SMP).
Comprueba entrada de solo lectura y pila alineada y escribible. Si tiene
éxito, adquiere la referencia del directorio y cierra su edición provisional.
El contexto inicial usa CS/SS de usuario e IF activo, sin IOPL ni permisos
de E/S. En i386 sin NX, la comprobación de entrada de solo lectura no
equivale a protección de ejecución de páginas.

Prueba reproducible, con imagen y VM desechables:

```sh
cmake -S . -B /tmp/kos-ring3-context -DKOS_RING3_CONTEXT_TEST=ON
cmake --build /tmp/kos-ring3-context --target ring3-context-test
```

La imagen inserta una tarea de prueba embebida. Se comprueba que un IRQ
del temporizador la desaloja y que se reanuda con CPL, pila, registros,
segmentos, DF y x87 intactos mientras alterna con un hilo de Ring 0; también
se comprueban los rechazos iniciales y la liberación del espacio. El
cargador ELF, las syscalls y la planificación de usuario en SMP no están
habilitados aquí. Los fallos de tarea se tratan en #102.


## Estado de #102: contención y recogida de fallos

Una excepción síncrona de una tarea CPL 3, confirmada por su marco de
hardware y su pila de entrada termina solo ese hilo. El planificador
consume el marco ya capturado, no lanza un segundo IRQ ni vuelve a usuario.
Los fallos de CPL 0 y los fallos de CPU no atribuibles a una tarea, como
doble fallo o machine check, conservan la ruta fatal. El diagnóstico no
lee bytes de las instrucciones; el resultado solo contiene vector, código,
EIP y CR2 para fallo de página.

La tarea muerta no queda disponible para el recolector hasta que perdió la
CPU y se cambió de pila. El recolector retira las referencias existentes,
libera el directorio y las pilas y solo entonces publica el resultado.
El padre puede consumirlo una vez por ID vía TakeUserFault (API interna de
consulta, no syscall); se descarta al desaparecer el padre. Las entradas
están acotadas y reservadas al crear el hijo; si no hay espacio, no se
inicia. Aún no se conceden handles a tareas CPL 3: su cierre por proceso se
integrará con los servicios de #109 y #111 cuando se expongan.

```sh
cmake -S . -B /tmp/kos-ring3-fault -DKOS_RING3_FAULT_TEST=ON
cmake --build /tmp/kos-ring3-fault --target ring3-fault-test
```

QEMU prueba la política con una puerta presente solo en la imagen de
prueba. La entrada es una interrupción de usuario real; los metadatos de
protección general, fallo de página e instrucción no válida los inyecta el
kernel de prueba. Se comprueba que la otra tarea sigue recibiendo CPU y no
hay fugas de espacios, frames o pila; no se ejecutan cargas externas ni se
provocan fallos de hardware para esta regresión.

## Estado de #103: copias de usuario acotadas

`<memory/uaccess.hpp>` ofrece `CopyFromUser`, `CopyToUser` y
`CopyStringFromUser` para el kernel. No reciben un identificador de espacio
externo: usan el directorio aislado de la tarea de usuario actual y
comprueban que coincide con CR3. Un buffer vacío de copia no toca punteros
ni páginas, pero exige un contexto de usuario válido. Los límites de la
ventana privada se verifican antes de sumar y se comprueba Present/User a
ambos niveles; la escritura requiere también RW.

El límite por llamada es 4096 bytes, incluido el NUL para cadenas. En
copias de tamaño fijo se valida todo el intervalo antes de escribir.
Las cadenas solo validan páginas hasta hallar el terminador; un límite
sin NUL, una página ausente o de solo lectura para escritura y otros
rechazos se devuelven sin modificar el destino. La capacidad del búfer
de kernel la declara su llamante, que debe suministrar memoria kernel
válida. No se debe mapear ni interpretar el búfer como un puntero remoto.

La copia es síncrona y no bloquea: el bloqueo de paginación y la máscara
local de IRQ mantienen estable el mapeo durante la comprobación y copia.
El primer corte exigía una sola CPU; #107 lo extiende a tareas fijadas a una CPU. No se devuelven
punteros de usuario; las futuras syscalls deben copiar a búferes del
kernel antes de dormir o encolar trabajo y copiar los resultados solo
cuando vuelvan a un contexto de usuario válido. No añade una syscall.

```sh
cmake -S . -B /tmp/kos-ring3-uaccess -DKOS_RING3_UACCESS_TEST=ON
cmake --build /tmp/kos-ring3-uaccess --target ring3-uaccess-test
```

La imagen de QEMU llama a los helpers desde una puerta de prueba y usa
direcciones sintéticas asignadas por el kernel de prueba. Verifica una
copia válida entre páginas, el rechazo sin escritura parcial, límites de
longitud, un espacio ajeno, y cadenas tanto con como sin terminador. La
puerta no está habilitada en la imagen normal.

## Estado de #104: llamadas al sistema versionadas

La [ABI i386 de Ring 3](user_syscall_abi.md) dispone de una puerta
dedicada y separada de la tabla heredada. Su primera versión permite
descubrir la versión, consultar los límites con una copia validada y
ceder el turno. La ejecución de ELF externos y las llamadas de consola
y salida del programa se abordan más adelante.

## Estado de #105: ELF32 estático y pila de arranque

`UserElf` es un cargador de kernel separado de `ELFLoader::LoadAndExecute`.
Valida la imagen entera antes de reservar páginas. El llamante suministra
un búfer ELF estable en memoria kernel y argumentos ya copiados a memoria
kernel. `Prepare` conserva la propiedad del directorio inactivo; `Start`
lo entrega al planificador de Ring 3, sin fallback a Ring 0. No se conecta
todavía al terminal, IDE o init.

- Subconjunto: ELF32 little-endian, i386, ET_EXEC. Solo PT_LOAD, PT_NULL y
  un PT_GNU_STACK no ejecutable. Sin PIE, intérprete, segmentos dinámicos
  ni TLS. No se usan cabeceras de sección ni direcciones físicas del ELF.
- Límites: imagen de 2 MiB (`KOS_KCC_USER_IMAGE_MAX`), 32 cabeceras de
  programa y segmentos (con su BSS) en toda la ventana privada por debajo
  de la guarda de la pila (`KOS_USER_MEMORY_MAX`). Los intervalos de
  páginas no pueden solaparse ni invadir la pila. La entrada debe estar en bytes de archivo de un segmento ejecutable.
- Se rechazan segmentos W+X; se aplican los permisos finales desde el
  mapeo inicial, las copias llenan solo el rango de archivo y el BSS queda
  a cero. La paginación i386 actual no tiene NX: que se rechace W+X en el
  ELF no impide que el procesador ejecute una página de datos.
- Pila de 64 KiB al final de la ventana privada y una guarda no presente
  debajo. ESP inicial alineado a 16 bytes, seguido de argc, argv[], NULL,
  envp vacío y AT_NULL. Hasta 16 argumentos de 128 bytes cada uno incluido
  el terminador; todas las direcciones que recibe el programa son propias.
- Un fallo de reserva devuelve error y libera las tablas y páginas de
  esa preparación. No se publica ninguna tarea antes de validar entrada,
  pila y directorio.

```sh
cmake -S . -B /tmp/kos-ring3-elf -DKOS_RING3_ELF_TEST=ON
cmake --build /tmp/kos-ring3-elf --target ring3-elf-test
```

QEMU arranca un ELF32 construido por el enlazador y comprueba argc/argv,
datos inicializados, BSS a cero, permisos, guarda y recogida de la tarea.
También verifica entradas inválidas y simula fallos de asignación durante
la construcción del espacio aislado. La prueba no cambia el lanzador
legado ni incluye el ELF de prueba en una imagen normal.



## Estado de #106: primer programa aislado desde la consola

Arranca KOs, inicia sesión y escribe:

```text
runuser "uno dos" tres
```

El comando construye la pila con los argumentos y solo ejecuta el
`hello-user.elf` incluido en el kernel. No acepta una ruta a otro ELF,
no se ejecuta al arrancar y no hace fallback al cargador Ring 0. En
el primer corte se limitaba a una CPU; #107 permite arrancarlo en una CPU
en línea de un sistema SMP. El CRT i386
lee argc y argv de la pila, llama a main y usa EXIT con el código que
retorna. El ejemplo verifica CPL 3, imprime los argumentos y sale con 42.

El padre concede al piloto únicamente salida de consola y consume el
resultado tras la limpieza. No se heredan archivos, red, gráficos ni
punteros del kernel. Tampoco se cambia el arranque o ejecución de
aplicaciones existentes. El padre limita la espera del piloto a unos
tres segundos de tiempo de kernel.

```sh
cmake -S . -B /tmp/kos-ring3-pilot
cmake --build /tmp/kos-ring3-pilot --target ring3-runuser-test
```

La prueba usa el teclado de QEMU y la consola de texto real, y verifica
argumentos, salida, estado, retorno al prompt y coexistencia con echo
legado. Tras #107, el comando también ejecuta el piloto en una máquina de
4 CPU, sin fallback a Ring 0.


## Estado de #107: Ring 3 en varias CPU

Cada tarea aislada se fija al crearla a una CPU en línea, incluido un
procesador secundario. No puede migrar ni compartir su directorio con
otro hilo todavía. El stub identifica la CPU por el ID de su LAPIC al
entrar desde usuario, sin usar el GS guardado del programa. Cada CPU
restaura su GS de kernel y selecciona su propio TSS y pila privilegiada.

El cambio de CR3 recarga las traducciones privadas antes de volver a
usuario. Las modificaciones de tablas compartidas avanzan una
generación atómica; el planificador sincroniza el TLB antes de
reanudar un contexto. La cola lista, las bajas y el cambio de pila
se coordinan con el bloqueo del planificador: solo se permite recoger
una tarea después de abandonar su pila y su directorio. La creación
publica un ID, no un puntero a un hilo que ya pueda terminar en otro
núcleo. Los bloques de control de hilos de usuario se devuelven al heap
al recogerlos, sin cambiar el comportamiento de delete en la ruta
legada. No se habilita migración ni mapeo dinámico compartido.

```sh
cmake -S . -B /tmp/kos-ring3-smp -DKOS_RING3_SMP_TEST=ON
cmake --build /tmp/kos-ring3-smp --target ring3-smp-test ring3-runuser-test
```

QEMU comprueba 1 y 4 vCPU, varias tareas por núcleo y rondas que reutilizan
direcciones virtuales privadas. Verifica ticks, registros y x87, estado de
salida desde la CPU esperada y recuperación de páginas. El recuento tiene
en cuenta las páginas que conserva el heap y exige que sus bytes
activos vuelvan a la línea base.

## Estado de #108: procesos, espera y contexto

El proceso aislado posee un espacio privado y un hilo, con un PID en un
rango separado de los procesos legados y un ID del hilo padre. El lanzador
copia UID, GID, directorio y, si corresponde, el terminal y su ventana.
No se heredan contraseñas, tablas de punteros ni descriptores de archivos.
La salida se concede aparte; no cambia de ventana si se cierra el
terminal de origen. PROCESS_INFO expone al hijo sus datos escalares y
una copia de su CWD. Todavía no ofrece operaciones de archivo ni un
cambio de CWD en el hijo (#109).

El padre espera un hijo concreto en el kernel y duerme bajo el
planificador. La cola de bajas despierta un recolector de kernel, así
que un proceso ocupado no puede demorar la limpieza por falta de
tiempo de idle. El recolector despierta al padre después de liberar
la pila y el directorio del hijo. El resultado se consume una vez e informa de
salida normal, excepción o cancelación; esperar no da acceso a hijos
ajenos. Una compilación de kcc-user tiene un plazo de 300 s; un programa
no tiene plazo y corre hasta que termina, se cierra su ventana o se pulsa
**Ctrl+C** en su terminal, que lo cancela. Si muere el padre, se descarta
el resultado pendiente y se cancelan sus hijos activos.

El Monitor de procesos enumera los procesos aislados mediante una copia
bajo bloqueo, no un puntero al hilo. Se puede cancelar desde un usuario
autenticado que sea propietario o root; el resultado llega al padre.
El control de prioridad, suspensión, migración y creación de hilos en
procesos aislados no se abre desde esta entrega.

```sh
cmake -S . -B /tmp/kos-ring3-proc -DKOS_RING3_PROCESS_TEST=ON
cmake --build /tmp/kos-ring3-proc --target ring3-process-test ring3-runuser-test
```

La primera prueba usa dos padres concurrentes con terminales
independientes, comprueba los hijos huérfanos y llama al mismo despachador
que el Monitor. La segunda
recorre la consola de texto de QEMU, cambia de directorio y valida
la salida, los argumentos y el código de retorno.


## Consola y archivos propios del proceso (#109)

Programas de texto del piloto, siempre en Ring 3, desde cualquiera de
los dos terminales:

    runuser ls /home/examples
    runuser cat /home/examples/faro.c
    runuser read

El último comando solicita una tecla al terminal que lo lanzó. Una
sesión autenticada también puede usar la carpeta /home/users/<UID>
si el operador ya la ha creado. El explorador muestra el nombre de la
cuenta en lugar del UID en la lista de /home/users, pero no cambia el
nombre en disco. La consola muestra ~ para el directorio de la cuenta
activa; cd ~ y cd ~/subcarpeta lo resuelven al UID de esa cuenta, y pwd
conserva la ruta real. Por ejemplo, con UID 0:

    runuser append /home/users/0/notas.txt 'texto de prueba'
    runuser cat /home/users/0/notas.txt

La escritura solo añade datos al final. Los comandos de muestra acotan
la salida capturada; no sustituyen todavía a los ejecutables heredados.
La política, los límites y la compatibilidad con FAT32 se detallan
en [la ABI de usuario](user_syscall_abi.md).

    cmake -S . -B /tmp/kos-ring3-io
    cmake --build /tmp/kos-ring3-io --target ring3-user-io-test

La prueba de consola usa imágenes desechables. El objetivo
ring3-process-test comprueba también que un handle de otro proceso
no funciona, que cerrar y reabrir no resucita un handle anterior,
que el recolector libera recursos y que dos terminales no mezclan teclas.

## Compilador y editores KCC (#110)

Un manifiesto con target=ring3 y una salida .uelf activa el flujo de
consola aislado. El frontend del IDE conserva la edición y la navegación;
tanto el compilador como el programa generado se ejecutan en Ring 3. La
salida compilada usa segmentos RX y RW separados y una marca de formato
que impide cargarla por el camino legado. Su runtime ofrece la biblioteca
de C, `float`, `double` y `long long`, ventanas, sonido y el renderizador
3D, que kcc-user compila desde sus fuentes junto con el programa; el juego
de ejemplo [Ceniza](ceniza.md) se compila y se ejecuta así, y dibuja con la
GPU si la hay, siempre [a través del kernel](user_syscall_abi.md#dispositivo-3d). Consulta la
[guía de KCC](kcc.md#ring-3-programs-kcc-user) para un ejemplo ejecutable
y los límites.

## Modo protegido por defecto (#113)

Las entradas normales de GRUB arrancan en modo protegido. El kernel
solo permite el cargador legado cuando el administrador arranca con el
token exacto **exec=legacy**, incluido en las dos entradas **LEGACY**.
Una sesión con UID 0 no activa ese modo. El cargador verifica esta
política incluso si se llega desde una llamada indirecta.

- **Shell gráfico y de texto:** las rutas .uelf y las órdenes explícitas
  kcc-user y run-kcc-user usan el cargador aislado. Un fallo de lectura,
  de validación o de ejecución nunca vuelve a probar en Ring 0. En
  protegido no se ejecuta /bin/*.elf. Se conservan las órdenes integradas
  del kernel, cd y los diagnósticos de runuser.
- **IDE:** el asistente gráfico crea proyectos target=ring3 con salidas
  .uelf en la carpeta privada del usuario. F5 y F9 usan el compilador
  aislado y su lanzador. Los proyectos legados se pueden abrir para
  editar, pero no compilar/ejecutar como Ring 0 en modo protegido. El
  IDE de texto se abre con `ide` desde la consola VGA protegida; también
  usa `kcc-user` y conserva la restricción de guardar en el espacio privado.
- **Explorador y lanzadores de escritorio:** .uelf abre un terminal que
  valida la imagen (el sufijo por sí solo no da permiso). El explorador
  no carga .elf: un programa de /bin abre un terminal con su nombre de
  comando solo si es uno de los incluidos en Ring 3 (`BundledCommand`). En modo protegido, los lanzadores de aplicaciones
  externas requieren una ruta absoluta .uelf. Los componentes
  incorporados al kernel no se cargan desde disco como ELF.
- **Init:** las tareas internas de arranque siguen funcionando. Se omiten
  /bin/init.elf y los programas externos de rc.local y services.cfg
  mientras no tengan un lanzador aislado con un contrato propio.
- **Ejecución indirecta:** las rutas .uelf de RunCommand y exec pasan
  al mismo cargador; las demás se rechazan antes del cargador legado
  en modo protegido.

Sigue siendo un piloto i386. Faro de Bruma ya usa el proyecto
`/home/examples/faro.kcc` con salida `faro.uelf`. Desde el IDE
gráfico protegido, F5 construye el juego y F9 lo ejecuta con el atlas de
su proyecto. Cualquier copia antigua `faro.elf` o `ide.elf` y los
demás binarios no migrados requieren arranque legado explícito. Ese modo
no aísla los binarios y la configuración de GRUB queda bajo control
del operador.

### Comprobación

El workflow **Ring 3** ejecuta QEMU con 1 y 4 CPU sobre copias de FAT32.
Comprueba el arranque normal, el rechazo de ejecutables legados y de
imágenes .uelf no válidas, la ejecución real en CPL3, los permisos de
memoria, la vida de las tareas y el comportamiento tras salidas y
excepciones. El probe de contexto/ABI que requiere un solo CPU tiene su
propia ejecución. Para exigirlo antes de fusionar, configura como
obligatorios los dos checks **Ring 3 isolation (1 vCPU)** y
**Ring 3 isolation (4 vCPU)** en la protección de la rama principal;
el YAML no puede imponer por sí solo esta regla de GitHub.

~~~sh
cmake -S . -B /tmp/kos-protected
cmake --build /tmp/kos-protected --target ring3-policy-test ring3-user-io-test
~~~
