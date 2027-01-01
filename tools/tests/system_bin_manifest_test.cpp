#include <lib/system_bin.hpp>
#include <cassert>
#include <cstdio>

using namespace kos::lib::system_bin;

static_assert(Resolve("ls", false).entry->capability == Capability::DirectoryRead);
static_assert(Resolve("DIR", false).entry == Resolve("ls", false).entry);
static_assert(Resolve("/BIN/LS.UELF", true).entry == Resolve("dir", false).entry);
static_assert(Resolve("/bin/dir.uelf", true).match == Match::Missing);
static_assert(Resolve("/home/users/0/ls.uelf", true).match == Match::Missing);
static_assert(Resolve("/bin/ls.elf", true).match == Match::Missing);
static_assert(Equal(CanonicalShellName("CLS"), "clear"));
static_assert(Equal(CanonicalShellName("NEOFETCH"), "hello"));
static_assert(Equal(CanonicalShellName("/bin/cls"), "/bin/cls"));
static_assert(IsShellAlias("cls") && IsShellAlias("neofetch") && !IsShellAlias("hello"));
static_assert(RetiredAliasPath("/BIN/CLS.ELF") && RetiredAliasPath("/bin/ls"));
static_assert(RetiredAliasPath("/bin/dir.elf") && RetiredAliasLeaf("NEOFETCH.ELF", false));
static_assert(!RetiredAliasPath("/home/users/0/ls.elf") && !RetiredAliasPath("/bin/ls.uelf"));
static_assert(!RetiredAliasLeaf("clear", false) && RetiredAliasLeaf("clear", true));
constexpr Entry WrongLs{"other", "/bin/other.uelf", "", "", 1, Capability::DirectoryRead, Image::Ls, Format::Elf32I386, true};
static_assert(!ValidManifest(&WrongLs, 1));
constexpr Entry WrongRead{"ls", "/bin/ls.uelf", "dir", "", 1, Capability::DirectoryRead, Image::HelloUser, Format::Elf32I386, true};
static_assert(!ValidManifest(&WrongRead, 1));
static_assert(Resolve("logs", false).entry->capability == Capability::LogRead);
static_assert(Resolve("/BIN/LOGS.UELF", true).entry == Resolve("LOGS", false).entry);
static_assert(Resolve("/home/users/0/logs.uelf", true).match == Match::Missing);
constexpr Entry WrongLogs{"other", "/bin/other.uelf", "", "", 1, Capability::LogRead, Image::Logs, Format::Elf32I386, true};
static_assert(!ValidManifest(&WrongLogs, 1));
constexpr Entry WrongLogImage{"logs", "/bin/logs.uelf", "", "", 1, Capability::LogRead, Image::Ls, Format::Elf32I386, true};
static_assert(!ValidManifest(&WrongLogImage, 1));
constexpr Entry LogsWithoutRead{"logs", "/bin/logs.uelf", "", "", 1, Capability::None, Image::Logs, Format::Elf32I386, true};
static_assert(!ValidManifest(&LogsWithoutRead, 1));
// The web server's listener role (#615) belongs to the webserver image only
constexpr Entry WrongServer{"other", "/bin/other.uelf", "", "", 1, Capability::TcpServer, Image::Webserver, Format::Elf32I386, true};
static_assert(!ValidManifest(&WrongServer, 1));
constexpr Entry ServerOtherImage{"webserver", "/bin/webserver.uelf", "", "", 1, Capability::TcpServer, Image::Ls, Format::Elf32I386, true};
static_assert(!ValidManifest(&ServerOtherImage, 1));
constexpr Entry ServerWithoutRole{"webserver", "/bin/webserver.uelf", "", "", 1, Capability::None, Image::Webserver, Format::Elf32I386, true};
static_assert(!ValidManifest(&ServerWithoutRole, 1));
#ifdef KOS_USER_PORTCHECK
static_assert(Resolve("webserver", false).entry->capability == Capability::TcpServer);
static_assert(Resolve("/BIN/WEBSERVER.UELF", true).entry == Resolve("WEBSERVER", false).entry);
#endif

constexpr Entry One{"one", "/bin/one.uelf", "alias", "", 1, Capability::None, Image::HelloUser, Format::Elf32I386, true};
constexpr Entry Two{"two", "/bin/two.uelf", "alias", "", 2, Capability::None, Image::HelloUser, Format::Elf32I386, true};
constexpr Entry Collision[]{One, Two};
static_assert(!ValidManifest(Collision, 2));
static_assert(Resolve(Collision, 2, "ALIAS", false).match == Match::Ambiguous);
static_assert(ValidManifest(&One, 1));
static_assert(Resolve(&One, 1, "ALIAS", false).entry == &One);
static_assert(Resolve(&One, 1, "alias", true).match == Match::Missing);
static_assert(Resolve("portcheck", false).match == Match::Found);
static_assert(Resolve("/BIN/PORTCHECK.UELF", true).match == Match::Found);
static_assert(Resolve("/home/users/root/portcheck.uelf", true).match == Match::Missing);
static_assert(Resolve("/home/users/0/portcheck.uelf", true).match == Match::Missing);
static_assert(Resolve("/bin/portch~1.uel", true).match == Match::Missing);
static_assert(Resolve("/bin/portcheck.elf", true).match == Match::Missing);
static_assert(Resolve("portcheck.uelf", false).match == Match::Missing);
static_assert(Resolve("portcheck", false).entry->version == 3);
static_assert(Resolve("portcheck", false).entry->image == Image::Portcheck);
static_assert(Resolve("portcheck", false).entry->capability == Capability::RootTcpDiagnostic);
constexpr Entry WrongPortRole{"portcheck", "/bin/portcheck.uelf", "", "", 2, Capability::RootTcpDiagnostic, Image::HelloUser, Format::Elf32I386, true};
static_assert(!ValidManifest(&WrongPortRole, 1));

static_assert(Resolve("traceroute", false).entry->capability == Capability::TraceDiagnostic);
static_assert(Resolve("/BIN/TRACEROUTE.UELF", true).entry->image == Image::Traceroute);
static_assert(Resolve("tracerouter", false).match == Match::Missing);
static_assert(Resolve("/home/users/0/traceroute.uelf", true).match == Match::Missing);
static_assert(Resolve("traceroute", false).entry->enabled);
static_assert(Resolve("traceroute", false).entry->image != Resolve("portcheck", false).entry->image);

static_assert(Resolve("browser", false).entry->capability == Capability::None);
static_assert(Resolve("/BIN/BROWSER.UELF", true).entry->image == Image::Browser);
static_assert(Resolve("/home/users/0/browser.uelf", true).match == Match::Missing);
static_assert(Resolve("/bin/browser.elf", true).match == Match::Missing);
static_assert(Resolve("browser", false).entry->image != Resolve("traceroute", false).entry->image);

static_assert(Resolve("kcurses", false).entry->capability == Capability::ForegroundConsole);
static_assert(Resolve("KCurses_Demo", false).entry == Resolve("kcurses", false).entry);
static_assert(Resolve("kcursers_demo", false).entry == Resolve("/bin/kcurses.uelf", true).entry);
static_assert(Resolve("/bin/kcurses_demo.uelf", true).match == Match::Missing);
static_assert(Resolve("/home/users/0/kcurses.uelf", true).match == Match::Missing);
static_assert(Resolve("kcursers_demo.elf", false).match == Match::Missing);
constexpr Entry AliasTwo{"two", "/bin/two.uelf", "new", "alias", 1, Capability::None, Image::HelloUser, Format::Elf32I386, true};
constexpr Entry BothAliases[]{One, AliasTwo};
static_assert(!ValidManifest(BothAliases, 2));
static_assert(Resolve(BothAliases, 2, "alias", false).match == Match::Ambiguous);
constexpr Entry DuplicateAlias{"two", "/bin/two.uelf", "alias", "alias", 1, Capability::None, Image::HelloUser, Format::Elf32I386, true};
static_assert(!ValidManifest(&DuplicateAlias, 1));

static_assert(Resolve("help", false).entry->image == Image::Help);
static_assert(Resolve("/bin/help.uelf", true).entry == Resolve("help", false).entry);
static_assert(Resolve("help", false).entry->capability == Capability::ForegroundConsole);
static_assert(Resolve("/home/users/0/help.uelf", true).match == Match::Missing);

static_assert(Resolve("kcc-user", false).entry->image == Image::KccUser);
static_assert(Resolve("/bin/kcc-user.uelf", true).entry == Resolve("kcc-user", false).entry);
static_assert(Resolve("kcc-user", false).entry->capability == Capability::ProjectCompiler);
static_assert(Resolve("/home/users/0/kcc-user.uelf", true).match == Match::Missing);
static_assert(Resolve("/bin/kcc.elf", true).match == Match::Missing);

static_assert(Resolve("runuser", false).entry->capability == Capability::RunUserDemo);
static_assert(Resolve("/bin/runuser.uelf", true).entry == Resolve("runuser", false).entry);
static_assert(Resolve("run-kcc-user", false).entry->capability == Capability::PrivateExec);
static_assert(Resolve("/bin/run-kcc-user.uelf", true).entry->image == Image::RunKcc);
static_assert(Resolve("/home/users/0/run-kcc-user.uelf", true).match == Match::Missing);

static_assert(Resolve("ps", false).entry->image == Image::Ps);
static_assert(Resolve("threads", false).entry->image == Image::Threads);
static_assert(Resolve("/bin/ps.uelf", true).entry == Resolve("ps", false).entry);
static_assert(Resolve("/bin/threads.uelf", true).entry == Resolve("threads", false).entry);
static_assert(Resolve("ps", false).entry->capability == Capability::None);
static_assert(Resolve("threads", false).entry->capability == Capability::None);
static_assert(Resolve("/home/users/0/ps.uelf", true).match == Match::Missing);

static_assert(Resolve("kill", false).entry->image == Image::Kill);
static_assert(Resolve("suspend", false).entry->image == Image::Suspend);
static_assert(Resolve("resume", false).entry->image == Image::Resume);
static_assert(Resolve("/bin/kill.uelf", true).entry->capability == Capability::ProcessControl);
static_assert(Resolve("/home/users/0/kill.uelf", true).match == Match::Missing);
constexpr Entry BadControlRole{"bad", "/bin/bad.uelf", "", "", 1, Capability::ProcessControl, Image::Ps, Format::Elf32I386, true};
static_assert(!ValidManifest(&BadControlRole, 1));
constexpr Entry WrongControlName{"kill", "/bin/kill.uelf", "", "", 1, Capability::ProcessControl, Image::Suspend, Format::Elf32I386, true};
static_assert(!ValidManifest(&WrongControlName, 1));

static_assert(Resolve("sleep", false).entry->image == Image::Sleep);
static_assert(Resolve("yield", false).entry->image == Image::Yield);
static_assert(Resolve("/bin/sleep.uelf", true).entry->capability == Capability::None);
static_assert(Resolve("/bin/yield.uelf", true).entry->capability == Capability::None);
static_assert(Resolve("/home/users/0/sleep.uelf", true).match == Match::Missing);
static_assert(Resolve("netstats", false).entry->image == Image::Netstats);
static_assert(Resolve("rxsnap", false).entry->image == Image::Rxsnap);
static_assert(Resolve("/bin/netstats.uelf", true).entry->capability == Capability::None);
static_assert(Resolve("/bin/rxsnap.uelf", true).entry->capability == Capability::None);
static_assert(Resolve("/home/users/0/rxsnap.uelf", true).match == Match::Missing);
static_assert(Resolve("cpustat", false).entry->image == Image::Cpustat);
static_assert(Resolve("/bin/cpustat.uelf", true).entry->capability == Capability::CpuTelemetry);
static_assert(Resolve("/home/users/0/cpustat.uelf", true).match == Match::Missing);
static_assert(Resolve("cpuload",false).entry->capability == Capability::CpuLoad);
static_assert(Resolve("/bin/cpuload.uelf",true).entry->image == Image::Cpuload);
static_assert(Resolve("/home/users/root/cpuload.uelf",true).match == Match::Missing);
static_assert(Resolve("cpumodel",false).entry->capability == Capability::None);
static_assert(Resolve("/bin/cpumodel.uelf",true).entry->image == Image::Cpumodel);
static_assert(Resolve("/home/users/root/cpumodel.uelf",true).match == Match::Missing);
constexpr Entry BadLoad{"bad", "/bin/bad.uelf", "", "", 1, Capability::CpuLoad, Image::Sleep, Format::Elf32I386, true};
static_assert(!ValidManifest(&BadLoad,1));
constexpr Entry BadTelemetry{"bad", "/bin/bad.uelf", "", "", 1, Capability::CpuTelemetry, Image::Sleep, Format::Elf32I386, true};
static_assert(!ValidManifest(&BadTelemetry, 1));
constexpr Entry BadExecRole{"bad", "/bin/bad.uelf", "", "", 1, Capability::PrivateExec, Image::HelloUser, Format::Elf32I386, true};
constexpr Entry BadDemoRole{"bad", "/bin/bad.uelf", "", "", 1, Capability::RunUserDemo, Image::KccUser, Format::Elf32I386, true};
static_assert(!ValidManifest(&BadExecRole, 1));
static_assert(!ValidManifest(&BadDemoRole, 1));

int main() {
    unsigned char trusted[64] = {0x7f, 'E', 'L', 'F', 1, 1, 1};
    trusted[16] = 2; trusted[18] = 3;
    unsigned char data[64]{};
    for (unsigned i = 0; i < sizeof(data); ++i) data[i] = trusted[i];
    assert(TrustedBytes(data, sizeof(data), trusted, sizeof(trusted)));
    assert(!TrustedBytes(data, 63, trusted, 64));
    data[63] = 1;
    assert(!TrustedBytes(data, 64, trusted, 64));
    data[63] = 0; data[4] = 2;
    assert(!TrustedBytes(data, 64, data, 64)); // ELF64 denied, even equal
    data[4] = 1; data[18] = 62;
    assert(!TrustedBytes(data, 64, data, 64)); // wrong architecture
    assert(!TrustedBytes(nullptr, 64, trusted, 64));
    std::puts("System /bin manifest, alias ambiguity and trusted bytes: PASS");
}

static_assert(Resolve("cpuquota", false).entry->capability == Capability::CpuAdmin);
static_assert(Resolve("/bin/cpuadapt.uelf", true).entry->image == Image::Cpuadapt);

static_assert(Resolve("gfxinfo", false).entry->image == Image::Gfxinfo);
static_assert(Resolve("/bin/logo.uelf", true).entry->image == Image::Logo);
static_assert(Resolve("logo32", false).entry->image == Image::LogoWindow);
static_assert(Resolve("/bin/logo32.uelf", true).entry->capability == Capability::None);
static_assert(Resolve("/home/users/0/logo32.uelf", true).match == Match::Missing);
static_assert(Resolve("gpuinfo", false).entry->capability == Capability::GpuInventory);
static_assert(Resolve("/bin/gputri.uelf", true).entry->image == Image::Gputri);

constexpr Entry BadGpuInventory{"badgpu", "/bin/badgpu.uelf", "", "", 1, Capability::GpuInventory, Image::Gputri, Format::Elf32I386, true};
static_assert(!ValidManifest(&BadGpuInventory, 1));

static_assert(Resolve("/bin/gpuscene.uelf", true).entry->image == Image::Gpuscene);
static_assert(Resolve("gpucompute", false).entry->capability == Capability::GpuCompute);
static_assert(Resolve("/bin/gpucompute.uelf", true).entry->image == Image::Gpucompute);
constexpr Entry BadCompute{"badcompute","/bin/badcompute.uelf","","",1,Capability::GpuCompute,Image::Gputri,Format::Elf32I386,true};
static_assert(!ValidManifest(&BadCompute,1));
static_assert(Resolve("gpuscene", false).entry->capability == Capability::None);

static_assert(Resolve("ipinfo", false).entry->capability == Capability::Ipinfo);
static_assert(Resolve("/bin/ipinfo.uelf", true).entry->image == Image::Ipinfo);
static_assert(Resolve("/home/users/root/ipinfo.uelf", true).match == Match::Missing);
constexpr Entry WrongIpinfo{"ipinfo", "/bin/ipinfo.uelf", "", "", 1, Capability::Ipinfo, Image::Portcheck, Format::Elf32I386, true};
static_assert(!ValidManifest(&WrongIpinfo,1));
constexpr Entry WrongIpinfoName{"other", "/bin/other.uelf", "", "", 1, Capability::Ipinfo, Image::Ipinfo, Format::Elf32I386, true};
static_assert(!ValidManifest(&WrongIpinfoName,1));
static_assert(Resolve("gfxinit", false).entry->image == Image::Gfxinit);
static_assert(Resolve("/bin/gfxclear.uelf", true).entry->capability == Capability::None);
static_assert(Resolve("cursor", false).entry->capability == Capability::CursorAdmin);
static_assert(Resolve("/home/users/root/cursor.uelf", true).match == Match::Missing);
constexpr Entry BadCursorAdmin{"badcursor", "/bin/badcursor.uelf", "", "", 1, Capability::CursorAdmin, Image::Gfxclear, Format::Elf32I386, true};
static_assert(!ValidManifest(&BadCursorAdmin, 1));
static_assert(Resolve("mousedbg", false).entry->image == Image::Mousedbg);
static_assert(Resolve("/bin/mousespace.uelf", true).entry->capability == Capability::MouseAdmin);
static_assert(Resolve("/home/users/root/mousespace.uelf", true).match == Match::Missing);
constexpr Entry WrongMouseAdmin{"mousespace", "/bin/mousespace.uelf", "", "", 1, Capability::MouseAdmin, Image::Mousedbg, Format::Elf32I386, true};
static_assert(!ValidManifest(&WrongMouseAdmin,1));
constexpr Entry WrongMouseName{"other", "/bin/other.uelf", "", "", 1, Capability::MouseAdmin, Image::Mousespace, Format::Elf32I386, true};
static_assert(!ValidManifest(&WrongMouseName,1));

static_assert(Resolve("hdainfo", false).entry->image == Image::HdaInfo);
static_assert(Resolve("/bin/hdainfo.uelf", true).entry->capability == Capability::None);
static_assert(Resolve("hdatone", false).entry->image == Image::HdaTone);
static_assert(Resolve("/bin/hdatone.uelf", true).entry->capability == Capability::None);
static_assert(Resolve("/home/users/root/hdatone.uelf", true).match == Match::Missing);

static_assert(Resolve("pipes",false).entry->image==Image::Pipes);
static_assert(Resolve("/bin/mkpipe.uelf",true).entry->capability==Capability::None);
static_assert(Resolve("rmpipe",false).entry->image==Image::Rmpipe);
static_assert(Resolve("/home/users/root/mkpipe.uelf",true).match==Match::Missing);

static_assert(Resolve("mqueues",false).entry->image==Image::Mqueues);
static_assert(Resolve("/bin/mkmq.uelf",true).entry->capability==Capability::None);
static_assert(Resolve("rmmq",false).entry->image==Image::Rmmq);
static_assert(Resolve("/home/users/root/mkmq.uelf",true).match==Match::Missing);

static_assert(Resolve("mqsend",false).entry->image==Image::Mqsend);
static_assert(Resolve("/bin/mqrecv.uelf",true).entry->capability==Capability::None);
static_assert(Resolve("/home/users/root/mqrecv.uelf",true).match==Match::Missing);

static_assert(Resolve("adduser",false).entry->capability==Capability::AccountAdmin);
static_assert(Resolve("/bin/passwd.uelf",true).entry->image==Image::Passwd);
static_assert(Resolve("/home/users/root/passwd.uelf",true).match==Match::Missing);
static_assert(Resolve("whoami",false).entry->image==Image::Whoami);
static_assert(Resolve("/bin/whoami.uelf",true).entry->capability==Capability::None);
static_assert(Resolve("/home/users/root/whoami.uelf",true).match==Match::Missing);

static_assert(kos::lib::system_bin::Resolve("su",false).entry->capability==kos::lib::system_bin::Capability::SessionControl);
