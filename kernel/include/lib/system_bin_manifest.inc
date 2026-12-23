// Canonical command, exact VFAT path, up to two optional command aliases, contract version,
// kernel-only capability, trusted embedded image, build availability.
// Consumed by system_bin.hpp and tools/system_bin.py. Never read from disk.
KOS_SYSTEM_BIN("portcheck", "/bin/portcheck.uelf", "", "", 1, RootLanDiagnostic, HelloUser, PortcheckEnabled)
KOS_SYSTEM_BIN("traceroute", "/bin/traceroute.uelf", "", "", 1, TraceDiagnostic, Traceroute, AlwaysEnabled)
KOS_SYSTEM_BIN("browser", "/bin/browser.uelf", "", "", 1, None, Browser, AlwaysEnabled)
KOS_SYSTEM_BIN("kcurses", "/bin/kcurses.uelf", "kcurses_demo", "kcursers_demo", 1, ForegroundConsole, KCurses, AlwaysEnabled)
KOS_SYSTEM_BIN("help", "/bin/help.uelf", "", "", 1, ForegroundConsole, Help, AlwaysEnabled)
KOS_SYSTEM_BIN("kcc-user", "/bin/kcc-user.uelf", "", "", 1, ProjectCompiler, KccUser, AlwaysEnabled)
KOS_SYSTEM_BIN("runuser", "/bin/runuser.uelf", "", "", 1, RunUserDemo, HelloUser, AlwaysEnabled)
KOS_SYSTEM_BIN("run-kcc-user", "/bin/run-kcc-user.uelf", "", "", 1, PrivateExec, RunKcc, AlwaysEnabled)
KOS_SYSTEM_BIN("ps", "/bin/ps.uelf", "", "", 1, None, Ps, AlwaysEnabled)
KOS_SYSTEM_BIN("threads", "/bin/threads.uelf", "", "", 1, None, Threads, AlwaysEnabled)
KOS_SYSTEM_BIN("kill", "/bin/kill.uelf", "", "", 1, ProcessControl, Kill, AlwaysEnabled)
KOS_SYSTEM_BIN("suspend", "/bin/suspend.uelf", "", "", 1, ProcessControl, Suspend, AlwaysEnabled)
KOS_SYSTEM_BIN("resume", "/bin/resume.uelf", "", "", 1, ProcessControl, Resume, AlwaysEnabled)
KOS_SYSTEM_BIN("sleep", "/bin/sleep.uelf", "", "", 1, None, Sleep, AlwaysEnabled)
KOS_SYSTEM_BIN("yield", "/bin/yield.uelf", "", "", 1, None, Yield, AlwaysEnabled)
