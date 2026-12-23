// Canonical command, exact VFAT path, optional command alias, contract version,
// kernel-only capability, trusted embedded image, build availability.
// Consumed by system_bin.hpp and tools/system_bin.py. Never read from disk.
KOS_SYSTEM_BIN("portcheck", "/bin/portcheck.uelf", "", 1, RootLanDiagnostic, HelloUser, PortcheckEnabled)
KOS_SYSTEM_BIN("traceroute", "/bin/traceroute.uelf", "", 1, TraceDiagnostic, Traceroute, AlwaysEnabled)
KOS_SYSTEM_BIN("browser", "/bin/browser.uelf", "", 1, None, Browser, AlwaysEnabled)
