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
| Explorador | [OpenEntry](../src/ui/system_components.cpp) navega, abre archivos editables/proyectos en IDE o indica que no hay visor; no ejecuta ELF directamente. | #110/#113: abrir un proyecto no habilita ejecución privilegiada. Si se añade apertura directa de ELF, debe pasar por la política común. |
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
  el directorio, que aún no se puede poner en ejecución.
- Se usa el pool de RAM baja de PMM (por debajo de 16 MiB) para mantener el
  alias de kernel estable y permitir el borrado inicial incluso si está
  activo un espacio legado: la ventana virtual de 16–32 MiB se superpone
  a parte del mapeo identidad. El tamaño virtual no garantiza 16 MiB de
  memoria física disponible. No se amplía el soporte de mapas de firmware.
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
