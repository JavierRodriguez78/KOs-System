# ADR: navegador i386 en espacio de usuario (#152)

**Estado:** propuesta para revisión. **Seguimiento:** #151. **Plataforma de referencia:** KOs/i386, Ring 3, QEMU TCG con 256 MiB.

## Decisión y orden de entrega

1. **Local:** visor nativo de páginas empaquetadas, HTML/CSS básico y sin JavaScript. No requiere red, GPU ni cambios en el kernel.
2. **Lectura HTTPS:** GET/HEAD HTTP/1.1 sobre IPv4, con cancelación y errores visibles; JavaScript apagado. No habilitar tráfico público antes de contar con aislamiento (#154), sockets/DNS (#158/#164), entropía (#153), UTC (#160), TLS mantenido (#166) y validación de certificados (#168).
3. **Interactivo:** JavaScript y DOM limitado para orígenes controlados. Conservar un modo sin scripts; un renderizador bloqueado no debe congelar la interfaz.

## Procesos, interfaces y propiedad

| Componente | Recursos propios | Contrato propuesto |
| --- | --- | --- |
| Interfaz Ring 3 | Ventana, barra de dirección, navegación e historial de la sesión | `Navigate(id, url)`, `Cancel(id)`, `Input(id, event)`; presenta el último fotograma completo y descarta mensajes de una navegación ya cancelada. |
| Servicio de red Ring 3 | DNS, sockets, validación TLS, almacén de confianza de solo lectura y temporizadores | `Fetch(id, origin, url, method, limits)`, `Headers(id, status, mime)`, `Chunk(id, offset, bytes)`, `End(id)` o `Error(id, reason)`. Autoriza destinos y redirecciones por sí mismo; no acepta un origen declarado por el motor como prueba de autorización. |
| Renderizador Ring 3 | DOM, estilo, layout, framebuffer propio y, más adelante, un runtime JS por documento | `Load(id, origin, mime)`, `Chunk`, `Input`, `Frame(id, seq, w, h, stride, bytes)`, `Error`. No obtiene sockets, archivos arbitrarios, CA, credenciales ni un handle de la ventana. |
| Kernel | Planificación, paginación, bloqueo acotado y capacidades ya autorizadas | IPC por operación y por proceso, sin entregar punteros del kernel, framebuffer directo ni tramas crudas. No ejecuta HTML, CSS, JS ni TLS. |

Los contratos son mensajes versionados, no syscalls nuevas acordadas. Cada buffer viaja por copia con tamaños validados antes de reservar; no hay punteros cruzados ni memoria compartida en el MVP. Límite inicial: fragmentos de 16 KiB, dos en vuelo por canal, un fotograma pendiente; se detiene el productor al llegar al límite. Validar dimensiones y multiplicaciones de tamaño antes de copiar píxeles. La UI presenta mediante [la API gráfica](gfx_api.md); la composición conserva su copia. Cerrar una pestaña, navegar o terminar un hijo invalida su generación, cancela solicitudes y libera recursos. Si no está listo el aislamiento IPC, solo se permite la primera fase con fixtures empaquetados; no se sustituye por un proceso privilegiado.

El gestor de orígenes (#155) distingue esquema, host y puerto, bloquea HTTP desde HTTPS y mantiene las páginas locales sin acceso de red. El servicio falla de forma explícita si no hay confianza, hora o entropía válidas. Las pruebas de escasez de recursos se realizan con fixtures locales y no activan servicios públicos.

## Matriz de compatibilidad propuesta

| Capacidad | Local | HTTPS lectura | Interactivo |
| --- | --- | --- | --- |
| HTML UTF-8: títulos, párrafos, listas, enlaces y estructura de bloques | Sí | Sí | Sí |
| CSS: selectores etiqueta/clase/ID, cascada, colores, margen, relleno, bordes y flujo de bloques | Sí | Sí | Sí |
| Imágenes | Solo fixtures soportados | PNG/JPEG acotados, tras su porte | Igual |
| JavaScript, DOM y eventos | No | No | Scripts clásicos del mismo origen; texto, atributos, selección básica, clic y temporizadores acotados |
| Formularios de red, login, cookies persistentes, extensiones, WebGL, vídeo/DRM y HTTP/2/3 | No | No | No |

La matriz publicada con la versión 0.1, con lo probado, lo medido y las decisiones pendientes, está en [browser-mvp.md](browser-mvp.md) (#174).

En la fase interactiva, `fetch` no se habilita hasta probar cancelación y el control de mismo origen del servicio. No se promete compatibilidad con aplicaciones web modernas. Ante un elemento no soportado se conserva el texto útil donde sea posible; ante tamaño o plazo excedido se muestra un error claro en la interfaz.

## Presupuestos iniciales y medición

Son **objetivos a validar**, no prestaciones medidas de un navegador que aún no existe:

| Métrica | Presupuesto propuesto en QEMU 256 MiB |
| --- | --- |
| Tamaño ELF32 estático | Objetivo inicial ≤256 KiB por ejecutable, no un límite del cargador protegido: la ruta actual de archivos .uelf admite hasta 2 MiB. Si un porte excede el presupuesto, revisar tamaños y memoria con #105/#157 antes de ampliarlo. |
| Memoria incremental con una pestaña | ≤32 MiB sumando los procesos, sus colas y copias de fotograma; heap JS inicialmente ≤8 MiB, dentro de ese total y de la ventana privada de 16 MiB del renderizador, descontando código, pila y buffers. |
| Entrada y presentación | HTML ≤1 MiB, CSS acumulado ≤256 KiB, 10 000 nodos por documento; superficie hasta 1024×768 XRGB8888 (3 MiB por búfer). |
| CPU y capacidad de respuesta | Renderizado por CPU; al HTML estático pintarse, media ≤5 % de una vCPU durante 5 s; latencia p95 ≤100 ms para cancelar o cerrar, incluso con una carga en curso. |
| Primera pintura | p95 ≤2 s en 1 vCPU desde la orden de abrir un fixture UTF-8 de 64 KiB, con escritorio ya listo; no incluye arranque de la VM o transferencia de Internet. |

Medir en QEMU TCG 256 MiB con 1 y 4 vCPU, misma revisión de KOs, binarios optimizados con el mismo toolchain y disco desechable. Para elegir porte, ejecutar 20 repeticiones por variante con idénticos fixtures y publicar ELF en disco, máximo incremental de páginas, CPU de invitado y primera pintura (p50/p95), más resultado de salida esperada, cancelación y límite de memoria. Registrar por separado el perfil local sin NIC y el de HTTPS con servidor de prueba local y certificados de fixture. No usar equipos físicos ni sitios públicos como referencia de aceptación de esta ADR. La medición automática por documento está en [browser-maintenance.md](browser-maintenance.md#budgets-measured).

**Referencia actual, sin navegador:** KOs `9bd827e`, QEMU 8.2.2 TCG, 256 MiB, sin NIC. El binario aislado `gfxdemo-user.elf` ocupa 17 872 bytes y es ELF32/i386. En tres arranques independientes por configuración, desde pulsar Intro con `gfxdemo` escrito hasta detectar el cuadrado de la aplicación mediante QMP:

| vCPU | Muestras (ms) | Mediana (ms) |
| --- | --- | ---: |
| 1 | 529, 532, 523 | 529 |
| 4 | 330, 520, 329 | 330 |

Es una medición de reloj del host: incluye latencia de entrada y sondeo de capturas a intervalos de hasta 180 ms más QMP, con otras cargas de prueba en el host. Sirve de referencia aproximada de la ruta gráfica actual, no como garantía, medición de HTML, comparación entre CPU o cumplimiento del p95. También pasó `ring3-graphics-demos-test` con 1 y 4 vCPU (ventanas, entrada, cierre y ejemplos C).

```sh
cmake -S . -B /tmp/kos-web-reference
cmake --build /tmp/kos-web-reference --parallel 4 --target iso diskimg
python3 tools/browser_graphics_baseline.py /tmp/kos-web-reference/mykernel.iso /tmp/kos-web-reference/images/kos-seed.img
cmake --build /tmp/kos-web-reference --target ring3-graphics-demos-test
```

## Dependencias: selección y mantenimiento

- Evaluar [Lexbor](https://lexbor.com/) para HTML/CSS. Compararlo con un visor mínimo solo en el corpus local; no prometer equivalencia en HTML mal formado. Validar árbol y cascada esperados con fixtures idénticos antes de decidir.
- Evaluar [QuickJS](https://bellard.org/quickjs/) en i386 antes de adoptarlo. Medir ELF, heap, interrupción temporal y recuperación tras terminación. No usar shell, módulos de sistema ni acceso a redes del runtime.
- En #166, la [sonda TLS 1.3 de laboratorio](browser-tls.md) porta Mbed TLS 4.1.2 a Ring 3, con verificación de certificados, entropía y UTC confiables, y sockets autorizados. La [política X.509 y raíces CA](browser-trust.md) de #168 verifica SAN y bundles versionados; no habilitar tráfico público sin una política completa de restricciones de confianza y mantenimiento vigente de la biblioteca.
- Al incorporar terceros, fijar versión y commit, guardar licencia y procedencia, separar parches locales y asignar un responsable antes de habilitar compilaciones de release. Revisar avisos mensualmente y al publicarse una alerta relevante. Cada actualización repite fixtures, comparación de presupuestos y smoke de QEMU; si un porte deja de ser mantenible, mantener la función deshabilitada. Inventario, verificación y procedimiento: [browser-maintenance.md](browser-maintenance.md) (#173).
