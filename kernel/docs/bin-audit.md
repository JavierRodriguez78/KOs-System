# BIN migration audit (#438)

Baseline 67fc264: 55 names without a dedicated executable and 37 packaged legacy apps.
Normal/Docker: 53 verified ELF32/i386 system images, 34 historical ELF files; 51 verified images
when the portcheck profile is disabled. ipinfo, logs and webserver are later additions, not among the original 55.
The following is a reproducible classification and test contract, not a claim that every
functional suite has passed in the current hosted run. The merge gate must pass separately.

## Original 55 names

| Command | Result / canonical path | Kernel role | Functional regression |
|---|---|---|---|
| adduser | /bin/adduser.uelf | AccountAdmin | ring3-account-admin-test |
| browser | /bin/browser.uelf | None | ring3-browser-offline-test |
| cls | Shell alias → clear | No child grant | ring3-clear-test |
| cpuadapt | /bin/cpuadapt.uelf | CpuAdmin | ring3-cpu-admin-test |
| cpuload | /bin/cpuload.uelf | CpuLoad | ring3-cpuload-test |
| cpumodel | /bin/cpumodel.uelf | None | ring3-cpumodel-test |
| cpuquota | /bin/cpuquota.uelf | CpuAdmin | ring3-cpu-admin-test |
| cpustat | /bin/cpustat.uelf | CpuTelemetry | ring3-cpustat-bin-test |
| cursor | /bin/cursor.uelf | CursorAdmin | ring3-presentation-bin-test |
| dir | Alias → /bin/ls.uelf | DirectoryRead | ring3-user-io-test |
| gfxclear | /bin/gfxclear.uelf | None | ring3-presentation-bin-test |
| gfxinfo | /bin/gfxinfo.uelf | None | ring3-presentation-bin-test |
| gfxinit | /bin/gfxinit.uelf | None | ring3-presentation-bin-test |
| gpucompute | /bin/gpucompute.uelf | GpuCompute | ring3-gpu-bin-test |
| gpuinfo | /bin/gpuinfo.uelf | GpuInventory | ring3-gpu-bin-test |
| gpuscene | /bin/gpuscene.uelf | None | ring3-gpu-scene-test |
| gputri | /bin/gputri.uelf | None | ring3-gpu-bin-test |
| hdainfo | /bin/hdainfo.uelf | None | ring3-hardware-diagnostics-test |
| hdatone | /bin/hdatone.uelf | None | ring3-hardware-diagnostics-test |
| help | /bin/help.uelf | ForegroundConsole | ring3-help-test |
| kcc-user | /bin/kcc-user.uelf | ProjectCompiler | ring3-kcc-bin-test |
| kcursers_demo | Alias → /bin/kcurses.uelf | ForegroundConsole | ring3-kcurses-top-test |
| kcurses | /bin/kcurses.uelf | ForegroundConsole | ring3-kcurses-top-test |
| kcurses_demo | Alias → /bin/kcurses.uelf | ForegroundConsole | ring3-kcurses-top-test |
| kill | /bin/kill.uelf | ProcessControl | ring3-process-control-test |
| logo | /bin/logo.uelf | None | ring3-presentation-bin-test |
| logo32 | /bin/logo32.uelf | None | ring3-presentation-bin-test |
| logout | /bin/logout.uelf (text session broker) | SessionControl | ring3-account-admin-test |
| mkmq | /bin/mkmq.uelf | None | ring3-mqueue-bin-test |
| mkpipe | /bin/mkpipe.uelf | None | ring3-pipe-bin-test |
| mousedbg | /bin/mousedbg.uelf | None | ring3-presentation-bin-test |
| mousespace | /bin/mousespace.uelf | MouseAdmin | ring3-presentation-bin-test |
| mqrecv | /bin/mqrecv.uelf | None | ring3-mqueue-payload-test |
| mqsend | /bin/mqsend.uelf | None | ring3-mqueue-payload-test |
| mqueues | /bin/mqueues.uelf | None | ring3-mqueue-bin-test |
| neofetch | Shell alias → hello | No child grant | ring3-help-test |
| netstats | /bin/netstats.uelf | None | ring3-net-diag-bin-test |
| passwd | /bin/passwd.uelf | AccountAdmin | ring3-account-admin-test |
| pipes | /bin/pipes.uelf | None | ring3-pipe-bin-test |
| portcheck | /bin/portcheck.uelf | RootTcpDiagnostic | portcheck-test |
| ps | /bin/ps.uelf | None | ring3-process-bin-test |
| resume | /bin/resume.uelf | ProcessControl | ring3-process-control-test |
| rmmq | /bin/rmmq.uelf | None | ring3-mqueue-bin-test |
| rmpipe | /bin/rmpipe.uelf | None | ring3-pipe-bin-test |
| run-kcc-user | /bin/run-kcc-user.uelf | PrivateExec | ring3-runuser-bin-test |
| runuser | /bin/runuser.uelf | RunUserDemo | ring3-runuser-bin-test |
| rxsnap | /bin/rxsnap.uelf | None | ring3-net-diag-bin-test |
| sleep | /bin/sleep.uelf | None | ring3-sleep-yield-test |
| sshd | Excluded: notice only (#209) | No socket or ELF | ring3-sshd-catalog-test |
| su | /bin/su.uelf (text session broker) | SessionControl | ring3-account-admin-test |
| suspend | /bin/suspend.uelf | ProcessControl | ring3-process-control-test |
| threads | /bin/threads.uelf | None | ring3-process-bin-test |
| traceroute | /bin/traceroute.uelf | TraceDiagnostic | ring3-traceroute-test |
| whoami | /bin/whoami.uelf | None | ring3-whoami-test |
| yield | /bin/yield.uelf (bare name stays shell-owned) | None | ring3-sleep-yield-test |

## Original 37 packaged applications

| Command | Current historical file | Protected mode route |
|---|---|---|
| audiodemo | /bin/audiodem.elf | Embedded Ring 3 / kernel broker |
| cat | /bin/cat.elf | Embedded Ring 3 / kernel broker |
| cd | /bin/cd.elf | Shell-owned |
| clear | Retired | Shell-owned |
| cube3d | /bin/cube3d.elf | Embedded Ring 3 / kernel broker |
| date | /bin/date.elf | Embedded Ring 3 / kernel broker |
| echo | /bin/echo.elf | Embedded Ring 3 / kernel broker |
| fputest | /bin/fputest.elf | Embedded Ring 3 / kernel broker |
| free | /bin/free.elf | Embedded Ring 3 / kernel broker |
| gfxdemo | /bin/gfxdemo.elf | Embedded Ring 3 / kernel broker |
| gfxtest | /bin/gfxtest.elf | Embedded Ring 3 / kernel broker |
| hardware_info_app | /bin/hardware.elf | Embedded Ring 3 / kernel broker |
| hello | Retired | Shell-owned |
| ide | /bin/ide.elf | Protected text IDE broker; desktop IDE separate |
| ifconfig | /bin/ifconfig.elf | Embedded Ring 3 / kernel broker |
| init | /bin/init.elf | Boot-only; excluded from scope (#97/#200) |
| kcc | /bin/kcc.elf | Explicit LEGACY only; use kcc-user |
| ls | Retired | /bin/ls.uelf (verified Ring 3) |
| lscpu | /bin/lscpu.elf | Embedded Ring 3 / kernel broker |
| lshw | /bin/lshw.elf | Embedded Ring 3 / kernel broker |
| mac | /bin/mac.elf | Ring 3 status; authenticated shell change |
| memtest | /bin/memtest.elf | Embedded Ring 3 / kernel broker |
| mkdir | /bin/mkdir.elf | Embedded Ring 3 / kernel broker |
| mv | /bin/mv.elf | Embedded Ring 3 / kernel broker |
| ping | /bin/ping.elf | Embedded Ring 3 / kernel broker |
| player | /bin/player.elf | Embedded Ring 3 / kernel broker |
| playogg | /bin/playogg.elf | Embedded Ring 3 / kernel broker |
| playwav | /bin/playwav.elf | Embedded Ring 3 / kernel broker |
| process_monitor_app | /bin/process_.elf | Embedded Ring 3 / kernel broker |
| pwd | /bin/pwd.elf | Embedded Ring 3 / kernel broker |
| reboot | /bin/reboot.elf | Root-confirmed power broker |
| rm | /bin/rm.elf | Embedded Ring 3 / kernel broker |
| shutdown | /bin/shutdown.elf | Root-confirmed power broker |
| smpbench | /bin/smpbench.elf | Embedded Ring 3 / kernel broker |
| ss | /bin/ss.elf | Embedded Ring 3 / kernel broker |
| top | /bin/top.elf | Embedded Ring 3 / kernel broker |
| tree | /bin/tree.elf | Embedded Ring 3 / kernel broker |

The protected shell never resolves a bare name by loading these historical Ring 0
files. Explicit legacy mode remains a separate opt-in contract. init boot handling
and the SSH stub are unchanged. No additional paths or capabilities are granted by alias.

## Verification and update

- The host audit compares the frozen inventory, runtime help catalog, manifest, shell
  alias table, bundled dispatch, seed directory (including full VFAT names), and each
  installed ELF byte with its own immutable reference in the actual kernel ELF.
  The negative audit rejects foreign images, duplicate alias files, missing images
  and truncated VFAT names on a disposable disk copy.
- The help regression checks all 94 catalog rows in normal text and GUI on 1/4 vCPU,
  and disabled-profile text on 1/4 vCPU; it logs a result per original name.
  Existing per-command suites exercise CPL3, permissions, negative
  grants and cleanup; availability alone is not functional or CPL3 evidence.
- Normal and Docker builds use the same seed builder. The Docker build runs the byte
  audit too; its explicit trusted VM entropy setting remains unchanged.
- There is no general POSIX PATH or alias executable. Use a bare command/alias or the
  exact canonical /bin/name.uelf; private marked .uelf files have ordinary permissions.
- A persistent data disk is never overwritten automatically. Back it up and install
  matching known-good system files from the same trusted seed offline; keep user data.
  Missing or altered installed images fail closed; never copy arbitrary writable
  binaries into /bin or fall back to .elf. For a fresh disposable disk, use the new seed.

Closure requires successful CI for the new tree and merge of #437 and #438.
This report does not claim physical hardware validation.
