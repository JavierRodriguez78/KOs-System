# CI nocturno completo (issue #465)

## Ejecución

El mismo workflow **Ring 3** que protege las PR y valida los pushes a
`main` se ejecuta diariamente a las 02:23 UTC (03:23 CET / 04:23 CEST).
En Actions > Ring 3 > Run workflow, seleccionar **main** para una
ejecución manual equivalente. No se crea una segunda matriz ni otro
conjunto de checks requeridos. El selector solo admite una optimización
de documentación para PR: push, schedule y workflow_dispatch conservan
el plan completo. Una ejecución manual sobre otra rama conserva las
pruebas normales pero no recibe el token de lectura del informe nocturno.

Se conservan los cinco shards de Ring 3 por CPU (1/4 vCPU), perfiles
normal, ring3-probes y ring3-media, las 13 familias NET (59 etapas),
Default LAN (red/navegador, consola normal y perfil deshabilitado),
HTTP, TLS, renderer aislado, motor JavaScript y fetch de páginas. La verificación conjunta
de receipts y los dos checks de aislamiento conservan sus nombres,
dependencias y comportamiento. El informe nocturno es **adicional**;
no reemplaza el CI de PR ni modifica la protección de ramas.
Los tests de red conservan los mismos laboratorios offline, TCG y
namespaces/fixtures aislados; la descarga de dependencias fijadas sigue
las políticas verificadas de CI. No implica soporte de hardware físico
ni pruebas con servicios de Internet públicos.

## Evidencia y métricas

Al terminar los checks se ejecuta `Nightly regression report` solo en
schedule y dispatch de main. Verifica el SHA, run, intento, evento,
plan completo, conclusiones de selección/cobertura/aislamiento y todos
los jobs esperados. Requiere el informe NET PASS de 59/59 con identidad
del mismo run. Usa la última ejecución de cada job (un éxito anterior
no esconde un fallo más reciente) y acepta evidencia válida de un
intento previo del mismo run. Un job nuevo que falle también bloquea.
Falta de matriz, identidad inválida o cobertura incompleta produce un
job fallido y una anotación de error; no un falso PASS.

El resumen de Actions y el artefacto `kos-nightly-metrics-attempt-N`
contienen el SHA, perfiles, resultado, duración desde la creación del
run hasta el último job de pruebas (incluye cola), minutos de runner
(sumados para todos los intentos, **no** minutos facturados), aciertos
y fallos de ccache, eventos de caché APT, reutilización TLS/CA, número
de cancelaciones/fallos y causas observadas. No se almacenan logs
crudos en el artefacto de métricas; las causas se restringen a
clasificaciones conocidas y los datos ausentes se indican como n/d.
Una falta de logs no se presenta como cero descargas.
Los logs/receipts de diagnóstico se conservan 7 días; las métricas
numéricas 30 días. El job usa exclusivamente permisos de lectura
`contents: read` y `actions: read`, el token efímero de Actions y
artefactos de ejecuciones de main. No envía datos ni alertas a terceros.

## Tendencias y alertas

Se consultan hasta 30 artefactos recientes del mismo workflow,
programados o manuales sobre main, por identidad de run, SHA, intento,
esquema y huella del plan/perfiles. La huella incluye workflows,
acciones locales, plan de shards, selector, informe NET y código de
métricas nocturnas; cambiar el plan reinicia la muestra. Los reportes
anteriores se leen como JSON acotado y validado, nunca se ejecutan ni
se extraen archivos del zip. Artefactos vencidos, inconsistentes o
inaccesibles se excluyen.

p50 usa las ejecuciones con cobertura y NET completos en el primer
intento; p95 usa nearest rank y se muestra solo a partir de 20
observaciones comparables. Los reintentos se reflejan en los costes y
causas, no se usan para calibrar latencia. Con al menos 7 muestras
comparables, se alerta solo si la duración observada supera **ambos**
umbrales: p50 +30% y p50 +5 minutos. No hay un límite artificial de
tiempo basado en una muestra inexistente. Los dos indicadores,
latencia y coste acumulado de runners, se analizan por separado.
Una superación del umbral marca el informe nocturno como fallido
para facilitar la investigación; no modifica ni relaja un check de PR.
Las notificaciones de GitHub Actions dependen de la configuración del
repositorio/usuario. Una ejecución correcta y sin regresión no emite
alerta. Una cancelación total de plataforma puede impedir que se
publique el resumen; la ausencia de evidencia nunca equivale a éxito.

## Diagnóstico y reintento

1. Abrir la ejecución y consultar el SHA, resumen nocturno y job
   `CI coverage`; confirmar estado de ambas CPU y NET 59/59.
2. Abrir exclusivamente el job fallido y su artefacto
   `ci-evidence-...-attempt-N`; los resultados NET de cada grupo
   conservan revisión/run/intento. Distinguir fallo de test, timeout,
   agotamiento de presupuesto, dependencia, cancelación por concurrencia
   o cancelación no atribuida; no inferir que falló el código si el log
   no lo demuestra.
3. Re-run failed jobs o reintentar el job concreto y sus dependientes.
   No repetir suites correctas. Comprobar el informe nuevo y su intento.
   No reducir los checks obligatorios ni saltarse Ring 3/NET para
   acelerar un merge.
4. Si el reporte indica regresión temporal, revisar cola, restauración
   de cachés, compilación y payload de shards, y comparar con la
   cohorte. Las muestras incompletas no calibran el umbral.

## Validación de la implementación

`python3 -B tools/tests/ci_nightly_test.py` prueba el punto de entrada
schedule y manual con metadatos/artefactos simulados, un informe NET
generado por el lector real de las 59 etapas, perfiles, matriz ausente,
fallos/cancelaciones, identidad de reintento, JSON/ZIP inválidos y
umbrales con muestra pequeña/suficiente. Se ejecuta también en el
shard de diagnóstico de 1 vCPU para que cambios futuros se verifiquen
en PR (sin consultar Internet desde el test). Las pruebas sintéticas no
constituyen una nocturna ejecutada en GitHub. La primera ejecución real
debe verificarse tras fusionar #464 y #465: confirmar full, los diez
shards, 59/59, todos los checks y el artefacto; posteriormente medir
tendencias y calibración con suficientes ejecuciones reales.
