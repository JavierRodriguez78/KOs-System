# Nombres largos en FAT32 (VFAT): primer hito

Seguimiento: [#115](https://github.com/JavierRodriguez78/KOs-System/issues/115).
Este corte permite resolver, leer, crear, renombrar y borrar nombres VFAT en FAT32.
También permite mover archivos entre directorios del mismo volumen.
No convierte el disco ni cambia el formato FAT16.

## Contrato del driver

- La entrada VFAT contiene hasta **255 unidades UTF-16LE**. Un carácter
  suplementario ocupa dos unidades. El driver convierte a **UTF-8 válido**,
  permite hasta **765 bytes** por nombre y **1.023 bytes** por ruta interna
  (sin contar el NUL). No trunca nombres para hacerlos coincidir.
- Se rechazan codificaciones inválidas, controles, caracteres prohibidos
  por FAT y espacios o puntos finales. `.` y `..` se procesan como
  componentes de navegación, no como nombres largos. No hay normalización
  Unicode; se compara sin distinguir mayúsculas ASCII y latinas básicas
  (incluidos acentos), y por código exacto en los demás alfabetos. Esto no es
  una promesa de colación Unicode completa de Windows.
- Cuando no hay una secuencia válida, el nombre disponible es su alias
  corto. Se verifican orden, tipo, checksum, campo de clúster, longitud,
  terminador, relleno y UTF-16. Se descartan etiquetas de volumen. Los
  alias siguen el juego de un solo byte histórico; la conversión completa
  de páginas OEM queda pendiente.
- `EnumDirV2` es un contrato **interno** del kernel: nombre visible, alias,
  atributos y tamaño. `EnumDir` y la tabla de syscalls conservan el
  tamaño y la representación de `DirEntry` (8.3). No exponer esta
  estructura directamente a Ring 3: coordinar una interfaz con tamaño y
  versión explícitos en [#109](https://github.com/JavierRodriguez78/KOs-System/issues/109).
- Las mutaciones usan tanto el nombre visible como su alias para localizar
  una entrada. Se rechazan las cadenas corruptas o ambiguas en vez de adivinar
  qué ranuras pertenecen al archivo.

## Planificación de alias (issue #119)

Planificar y escribir son operaciones separadas. Al planificar un nombre
nuevo, FAT32 comprueba primero si ese nombre ya existe, comparándolo
contra los nombres largos **y** los alias del directorio. Un nombre que
solo cambia de mayúsculas no crea otra entrada. Después elige:

1. Su alias 8.3 directo, si se puede representar y está disponible.
   Al crear nombres ASCII que caben de forma exacta en 8.3, el driver
   mantiene la convención histórica de almacenar el alias en mayúsculas.
2. En otro caso, un prefijo limpio, `~1`, `~2`, etc.; hasta tres bytes de
   extensión. Los espacios y puntos del prefijo se omiten, y los caracteres
   que no se pueden representar como alias se representan con `_`.
   Se comprueba cada candidato contra ambos tipos de nombre.

Los nombres de dispositivo reservados se rechazan. El resultado depende
solo del estado del directorio; no se reasignan alias que ya están en uso.
Un error de lectura o el agotamiento de candidatos no autoriza una
escritura. La comprobación de los nombres cortos existentes usa esta misma
política. La inserción de grupos LFN conserva el bloqueo de la capa de
archivos desde la elección hasta publicar la entrada.

## Creación y escritura (issue #120)

- Un grupo se guarda en ranuras contiguas del directorio, aunque crucen
  sectores o clústeres. Se pueden usar ranuras borradas o extender el
  directorio con clústeres nuevos. Si se consume el fin del directorio,
  se conserva un marcador al final o un EOC real.
- Primero se preparan datos y slots LFN. El sector con la entrada corta se
  escribe al final. Ante un fallo recuperable se restauran los sectores
  tocados y se liberan las nuevas cadenas. Si la restauración falla, el
  driver deja de aceptar escrituras durante ese montaje. **No es un
  sistema transaccional ante un corte eléctrico**; no hay journal.
- Reemplazar contenido usa una cadena nueva y conserva la entrada
  anterior hasta comprobar que se pudo publicar el nuevo tamaño y
  clúster. Añadir datos no modifica el contenido anterior al EOF.
  Se admiten archivos vacíos sin asignar un clúster de datos.
- Se actualizan ambas copias FAT cuando están configuradas en espejo.
  El número de clústeres libres de FSInfo se marca desconocido para no
  anunciar una cifra obsoleta. Los volúmenes con FAT activa no
  espejada no aceptan escrituras en este corte.
- `mkdir -p` publica cada carpeta por separado. Si falla en una carpeta
  posterior, las carpetas anteriores que ya se crearon se conservan.

## Renombrado, movimiento y borrado (issue #121)

- Se pueden renombrar archivos y carpetas dentro de su directorio. Un
  archivo se puede mover a otro directorio del mismo volumen. **No se
  mueven carpetas entre directorios**: eso exigiría actualizar `..` y
  comprobar los descendientes. No se sobrescribe un destino existente.
- Renombrar conserva los atributos, marcas de tiempo, tamaño y clúster de
  datos. Al cambiar el nombre desaparecen los alias que ya no correspondan.
  Un cambio solo de mayúsculas puede conservar el alias de la misma entrada.
- Se valida la secuencia LFN original, aunque cruce un sector o clúster.
  La entrada corta y las ranuras correspondientes se actualizan con las
  copias previas de ambos directorios disponibles para recuperar un fallo.
  Si el destino no cabe o falla la escritura, se conserva el origen
  siempre que el medio permita restaurar los sectores.
- Se borran archivos y carpetas vacías, nunca el árbol de una carpeta
  con contenido. El driver retira el grupo del directorio antes de liberar
  los clústeres. Si el dispositivo sigue fallando e impide liberar la cadena
  o restaurar sectores, se bloquean escrituras hasta el siguiente montaje
  y se debe revisar el volumen. No hay garantía ante un corte eléctrico.

## Límites de los consumidores

| Consumidor | Compatibilidad en este corte |
| --- | --- |
| Driver FAT32: leer, enumerar y modificar | Componentes UTF-8 y alias 8.3. |
| Syscalls existentes de archivo | Hasta 159 bytes de ruta normalizada; CWD hasta 127. Rechazo explícito si no cabe. |
| Cargador ELF | Usa el resolver del driver, mantiene el límite de tamaño ELF y las rutas de arranque; unos pocos alias históricos de `/BIN` son explícitos. |
| Consolas y utilidades | `ls`/`dir`, `cd`, `cat`, `mkdir`, `mv` y `rm` aceptan rutas largas, dentro de los límites de la ABI. |
| Explorador | Sigue usando la enumeración 8.3; migración y glifos en #123. |
| IDE y KCC | Sin cambios en manifiesto, árbol, compilación o ruta de salida; #124. |
| Generador de imágenes | Imagen de arranque normal sin cambios; prueba con imagen temporal y snapshot. |

## Rutas largas en ambas terminales (issue #122)

Usa comillas para que un nombre con espacios sea un solo argumento.
Ambas terminales conservan UTF-8 en `argv` y despachan la misma lista de
argumentos, sin reconstruir el comando a partir de los nombres de archivo.

```text
dir -l "/Documentos de prueba/Copia de trabajo"
cd "/Documentos de prueba/Copia de trabajo"
cat "Texto de edici\u{f3}n.txt"
mkdir "Secci\u{f3}n nueva"
mv "Texto de edici\u{f3}n.txt" "Secci\u{f3}n nueva/Informe.txt"
rm "Secci\u{f3}n nueva/Informe.txt"
```

- Las comillas simples son literales. Dentro de comillas dobles o sin
  comillas, `\u{HEX}` introduce un carácter Unicode, incluso con el
  teclado US actual. No se requiere cambiar la distribución del teclado.
  Los argumentos que ya llegan en UTF-8 se conservan.
- El listado muestra las rutas largas entre comillas. Como estos dos
  terminales todavía usan glifos de un byte, los caracteres no ASCII se
  muestran como escapes reversibles. `ls -l` muestra también el alias
  8.3, útil para nombres que superan los límites de la terminal. No
  cambia la representación UTF-8 en el driver. No añade un teclado
  español ni una fuente Unicode.
- Una línea admite hasta 255 bytes y 16 tokens, incluido el comando.
  Las comillas incompletas, escapes Unicode inválidos o exceso de
  argumentos no ejecutan el comando. La ruta normalizada admite 159
  bytes (127 para `cd`); si no cabe, se rechaza sin truncar. El campo
  histórico de texto `cmdline` mantiene su tamaño; las utilidades leen
  `argv`. Un nombre que empieza por guion puede pasarse con `--` o
  con el prefijo `./`.
- El IDE KCC admite rutas VFAT en [proyectos de formato 1](kcc.md#opening-a-kcc-project-in-the-desktop-ide).

## Explorador de archivos

- Muestra el nombre largo y conserva la ruta completa para navegar o
  actuar sobre el elemento. Las filas estrechas terminan en puntos
  suspensivos. Al seleccionar una, se ve también su alias 8.3. Los
  acentos españoles y la ñ tienen glifo; otros caracteres se dibujan
  como escapes `\u{HEX}`, sin recortar el escape a medias.
- Pulsa una fila para seleccionarla; vuelve a pulsarla o usa Enter para
  abrirla. Los archivos de texto y código se abren en el IDE con su
  ruta exacta. Si excede los 127 bytes del IDE, se indica el límite en
  lugar de abrir otra ruta. Los proyectos KCC conservan sus propios
  límites.
- `New folder` crea una carpeta; `Rename` (o F2) cambia el nombre;
  `Delete` pide confirmación explícita con Y. Esc cancela. Para escribir
  acentos con el teclado actual, usa `\u{F3}` para ó, por ejemplo
  `Secci\u{F3}n nueva`. Ctrl+U limpia el campo de nombre.
- Las escrituras dependen del driver. No se sobrescribe al renombrar,
  no se borra de forma recursiva y `/bin` sigue protegido. Se mantienen
  el límite de 64 entradas visibles por directorio (paginadas) y el
  límite de 1.023 bytes por ruta del driver VFAT.

## Prueba reproducible

Desde la copia de desarrollo, generar una ISO de prueba y ejecutar:

```sh
cmake -S . -B /tmp/kos-vfat-probe -DKOS_VFAT_READ_TEST=ON -DKOS_CPUS=1
cmake --build /tmp/kos-vfat-probe --target iso -j4
bash tools/vfat_read_test.sh /tmp/kos-vfat-probe/mykernel.iso
```

El script no usa `disk.img` del proyecto. Genera volúmenes desechables
FAT32/FAT16 y valida lectura cruzando clústeres, alias, enumeración y
regresión corta. En otro disco temporal, escribe desde KOs; después usa
`mtools` y `fsck.fat -n` para comprobar los nombres, alias, contenido y
estructuras del volumen después de reiniciar KOs. En la prueba se simula un fallo al publicar la
entrada corta (incluso si la escritura había llegado al disco) y otro al
asignar el siguiente clúster. No es una simulación de pérdida eléctrica.
`KOS_VFAT_READ_TEST` está apagado por defecto. El target `iso` también actualiza `output/mykernel.iso` en la
copia donde se compila, así que para uso normal volver a compilar sin la
opción de prueba.

Para comprobar ambas terminales en QEMU con el mismo ISO de prueba:

```sh
python3 tools/vfat_shell_test.py /tmp/kos-vfat-probe/mykernel.iso
```

El script arranca por separado los modos de texto y gráfico, inicia
sesión con la cuenta del disco desechable y comprueba el listado, la
lectura relativa y absoluta, los alias 8.3, `mkdir`, `mv` y `rm`.
Al apagar cada VM, comprueba los resultados con mtools y fsck.fat.

Para comprobar el Explorador: `python3 tools/vfat_explorer_test.py /tmp/kos-vfat-probe/mykernel.iso`.
La prueba usa la ventana real con eventos de interfaz, comprueba el
archivo exacto abierto en el IDE, las acciones sobre un disco temporal
y el resultado en el host mediante mtools y fsck.fat.

## Imágenes de compilación y discos persistentes

- `diskimg` prepara `build/images/kos-seed.img`: plantilla FAT32 con
  `/bin/*.elf` y configuración de arranque corta. Los recursos de
  `/home/examples` y `/usr/share/sounds` conservan nombres VFAT.
- `diskimg-vfat-fixture` prepara `build/images/kos-vfat-fixture.img`
  con los recursos de `tools/fixtures/vfat/`, incluidos el fichero 8.3
  `VFAT8.TXT` y `Recursos de edición/Plano del faro.txt`.
- `disk-local` y los objetivos habituales de QEMU inicializan
  `disk.img` en la raíz del proyecto solo si falta. `diskimg`,
  `diskimg-vfat-fixture` y `clean` no lo modifican. Si el disco ya es
  FAT16, no se convierte. Docker solo copia la plantilla a `/data/disk.img`
  cuando no existe; actualizar la imagen no sustituye un volumen existente.
- La compilación trabaja en un fichero nuevo, lo comprueba con
  `fsck.fat -n` y publica el resultado solo cuando la copia termina.

### Linux y WSL

```sh
cmake -S . -B build
cmake --build build --target vfat-image-test -j4
```

La prueba arranca con QEMU en modo snapshot, verifica los binarios y
recursos con mtools, y compara el SHA-256 de un disco FAT16 temporal antes
y después de pasarlo al inicializador. No usa el disco de trabajo.

Para copiar un fichero fuera de línea, apaga primero QEMU o el contenedor
que usa el disco y trabaja sobre **una copia nueva**. Por ejemplo, en
Linux con GNU `cp`:

```sh
test ! -e disco-vfat-copia.img && test ! -L disco-vfat-copia.img &&
  cp --no-clobber -- disk.img disco-vfat-copia.img
fsck.fat -n disco-vfat-copia.img
```

Solo después de confirmar que la copia es **FAT32**, copia un recurso con
`mcopy -i disco-vfat-copia.img 'Notas de edición.txt' ::/HOME/` y verifica
el nombre con `mdir -i disco-vfat-copia.img ::/HOME`. Omite
`MTOOLS_NO_VFAT` para nombres largos. No formatees ni conviertas el
disco original para actualizar su contenido.

### Fixture equivalente en Windows

En Administración de discos, crea un **VHD/VHDX desechable nuevo** de
128 MiB, por ejemplo `kos-vfat-fixture-windows.vhdx`. Selecciona solo ese
disco virtual nuevo, inicialízalo como MBR y crea un único volumen FAT32
etiquetado `KOSVFAT`, con letra. No uses un disco físico ni un VHD con datos.
Desde el repositorio:

```powershell
.\tools\vfat_fixture_windows.ps1 -VhdPath "C:\Temp\kos-vfat-fixture-windows.vhdx"
```

El script no monta, formatea ni borra discos. Solo copia al VHD indicado
si está montado, el volumen es FAT32 y aún no existe `HOME`. Lee de vuelta
los mismos recursos y compara sus SHA-256; `-VerifyOnly` solo verifica.
Desmonta el VHD antes de compartirlo o convertirlo a **otro** fichero para
QEMU (conserva el original). La prueba Windows utiliza recursos
equivalentes a los de Linux, no exige que los alias generados ni la imagen
sean idénticos byte a byte.

## Ida y vuelta de Faro (#126)

### Suite automatizada (Linux/WSL + QEMU)

```sh
cmake -S . -B build-vfat -DKOS_VFAT_READ_TEST=ON -DKOS_CPUS=1
cmake --build build-vfat --target vfat-roundtrip-test -j4
```

La suite solo usa imágenes temporales. Abre un proyecto Faro 8.3 y otro
VFAT sobre una partición MBR/FAT32. Prueba F5/F9 en ambos, y en VFAT usa
el árbol y F8 para abrir la cabecera anidada con el nombre exacto. Guarda
una corrección, arranca el mismo disco en una VM nueva, verifica los
primeros bytes guardados y escribe una segunda versión. En ambas fases
mtools verifica el nombre visible, los bytes y el mismo alias 8.3. Verifica
también que los recursos y fuentes del proyecto corto no cambian.
`fsck.fat -n` comprueba una extracción temporal de la partición final.

El atlas largo solo está en `run.cwd`; la imagen de prueba no contiene
`/home/examples/faro-art.bmp`. Cada ejecución deja una marca solo tras
cargar el atlas y presentar un fotograma. La marca del primer F9 no puede
hacer que pase el segundo. La matriz repite las pruebas de Unicode
(UTF-8/UTF-16), de disco lleno, fallos de escritura inyectados, remontaje,
terminales, Explorador y creación de imágenes.

Esto no simula un corte de corriente. VFAT no tiene diario ni garantiza
la atomicidad de una operación interrumpida. En caso de apagado
imprevisto, comprueba fuera de línea **una copia** con `fsck.fat -n` antes
de intentar repararla.

### Prueba manual con Windows nativo

1. Compila las aplicaciones y genera el árbol de prueba en una carpeta
   nueva y accesible desde Windows:

   ```sh
   cmake --build build-vfat --target apps
   python3 tools/vfat_kcc_test.py --stage output/faro-windows-input
   ```

2. En Administración de discos de Windows, crea y monta un **VHDX
   desechable nuevo** con una sola partición MBR/FAT32, letra asignada y
   etiqueta `KOSVFAT`. Copia el árbol con PowerShell desde este repositorio:

   ```powershell
   .\tools\vfat_fixture_windows.ps1 -VhdPath "C:\Temp\kos-vfat-fixture-faro.vhdx" -FaroTree .\output\faro-windows-input
   ```

3. Desmonta el VHDX y conviértelo a un **fichero nuevo**, nunca a un
   dispositivo ni al disco de trabajo. Desde WSL, en el repositorio:

   ```sh
   test ! -e output/faro-desde-windows.img && test ! -L output/faro-desde-windows.img &&
     qemu-img convert -f vhdx -O raw /mnt/c/Temp/kos-vfat-fixture-faro.vhdx output/faro-desde-windows.img
   python3 tools/vfat_kcc_test.py build-vfat/mykernel.iso --windows-raw output/faro-desde-windows.img --result-dir output/faro-windows-result
   ```

   KOs prueba una copia, compara el SHA-256 del original, y deja los dos
   registros, `results.json` y `faro-verified.img` en el directorio de
   resultados nuevo. La procedencia Windows la confirma quien hizo la
   copia, no el programa.

4. Convierte el resultado a **otro VHDX** nuevo con `qemu-img convert -f
   raw -O vhdx` y un nombre `kos-vfat-fixture-*.vhdx`. Móntalo en solo
   lectura. PowerShell verifica que Windows enumera la cabecera con
   el nombre largo exacto, su hash final y las pruebas de ambos juegos:

   ```powershell
   .\tools\vfat_fixture_windows.ps1 -VhdPath "C:\Temp\kos-vfat-fixture-verificado.vhdx" -FaroTree .\output\faro-windows-input -VerifyOnly -ResultsJson .\output\faro-windows-result\results.json
   ```

### Resultados del 17 de diciembre de 2026

- WSL/QEMU: pasaron el recorrido individual y la matriz completa en la
  repetición: imágenes, Faro, lectura FAT16 y lectura/escritura FAT32,
  terminal de texto, terminal gráfica y Explorador.
- Una primera ejecución de la matriz devolvió
  `kcc: cannot write /LEGACY/FARO.ELF`. No reapareció al repetir la
  matriz; no se atribuye a una causa ni se afirma que esté corregido.

**Validación nativa Windows pendiente:** el procedimiento está preparado,
pero una ejecución con Linux/mtools no sustituye la copia y la lectura
sobre FAT32 montado por Windows. No declarar cerrado el hito #115 solo
con la validación en QEMU.
