#include <ui/kcc_project.hpp>

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

using namespace kos::ui::kcc_project;

namespace {
constexpr char kPath[] = "/home/examples/faro.kcc";
constexpr char kValid[] =
    "# versioned project\r\nformat = 1\r\nname=Faro de Bruma\r\n"
    "author=Javier Rodríguez\r\nentry=faro.c\r\noutput=faro.elf\r\nrun.cwd=.\r\n"
    "tree.dir=faro-src\r\n tree.dir=other\r\nasset=faro-art.bmp\r\n"
    "asset=other/a.bmp\r\nrun.arg=first value\r\nrun.arg=key=value";
Manifest project{};

Result ParseText(const std::string& text, const char* path = kPath) {
    return Parse(path, text.data(), static_cast<uint32_t>(text.size()), project);
}

std::string Replace(const char* from, const char* to) {
    std::string text = kValid;
    const auto at = text.find(from);
    assert(at != std::string::npos);
    text.replace(at, std::strlen(from), to);
    return text;
}

void Reject(const std::string& text, const char* error, uint32_t line) {
    const auto result = ParseText(text);
    assert(result.error && std::strstr(result.error, error));
    assert(result.line == line);
}
}

int main() {
    assert(IsManifestPath("FARO.KCC"));
    assert(!IsManifestPath("faro.kcc.txt") && !IsManifestPath(nullptr));
    assert(!ParseText(kValid).error);
    assert(std::strcmp(project.path, kPath) == 0);
    assert(std::strcmp(project.root, "/home/examples") == 0);
    assert(std::strcmp(project.name, "Faro de Bruma") == 0);
    assert(std::strcmp(project.author, "Javier Rodríguez") == 0);
    assert(std::strcmp(project.entry, "/home/examples/faro.c") == 0);
    assert(std::strcmp(project.output, "/home/examples/faro.elf") == 0);
    assert(std::strcmp(project.cwd, "/home/examples") == 0);
    assert(project.dir_count == 2 && std::strcmp(project.dirs[1], "/home/examples/other") == 0);
    assert(project.asset_count == 2 && std::strcmp(project.assets[1], "/home/examples/other/a.bmp") == 0);
    assert(project.arg_count == 2 && std::strcmp(project.args[0], "first value") == 0 &&
           std::strcmp(project.args[1], "key=value") == 0);

    BuildPlan plan{};
    assert(!PlanBuild(project, true, plan));
    assert(std::strcmp(plan.compile, "/bin/kcc.elf --project -o ./faro.elf ./faro.c") == 0);
    assert(std::strcmp(plan.run, "/home/examples/faro.elf \"first value\" key=value") == 0);
    assert(std::strcmp(plan.cwd, "/home/examples") == 0);
    assert(std::strcmp(plan.output, "/home/examples/faro.elf") == 0);

    const auto args = [](const std::string& tail) {
        return "format=1\nname=Test\nentry=src/start.c\noutput=out/prog.elf\nrun.cwd=data\n" + tail;
    };
    assert(!ParseText(args("run.arg=\"bad\"")).error);
    assert(PlanBuild(project, true, plan));
    assert(!PlanBuild(project, false, plan) && !plan.run[0]);
    assert(!ParseText(args("run.arg=bad\targ")).error);
    assert(PlanBuild(project, true, plan));
    // 27-byte executable path, two separators, and 98 bytes in the arguments.
    const std::string limit = "run.arg=" + std::string(63, 'a') + "\nrun.arg=" + std::string(35, 'b');
    assert(!ParseText(args(limit)).error);
    assert(!PlanBuild(project, true, plan) && std::strlen(plan.run) == 127);
    assert(std::strcmp(plan.cwd, "/home/examples/data") == 0);
    assert(!ParseText(args(limit + "b")).error);
    assert(PlanBuild(project, true, plan));
    assert(!ParseText(args("run.arg=ok"), "/12345678/12345678/12345678/12345678/12345678/12345678/12345678/12345678/12345678/12345678/12345678/12345678/x.kcc").error);
    assert(!PlanBuild(project, false, plan)); // Compile paths are relative to the project root.

    const auto minimal = "format=1\nname=x\nentry=SRC/A.C\noutput=A.ELF\nrun.cwd=bin";
    assert(!ParseText(minimal, "/X.KCC").error);
    assert(std::strcmp(project.cwd, "/bin") == 0 && std::strcmp(project.entry, "/SRC/A.C") == 0);
    assert(!project.author[0] && project.dir_count == 0 && project.asset_count == 0 && project.arg_count == 0);

    Reject("", "Empty", 0);
    Reject(Replace("entry=faro.c\r\n", ""), "Required", 0);
    Reject(Replace("format = 1", "format = 2"), "Unsupported", 2);
    Reject(Replace("format = 1", "unknown = 1"), "Unknown", 2);
    Reject(Replace("format = 1", "format 1"), "Expected", 2);
    Reject(Replace("format = 1", "format = \t"), "Empty", 2);
    Reject(std::string(kValid) + "\nname=second", "Duplicate", 14);
    Reject(std::string(kValid) + "\n" + std::string(1, '\0'), "character", 14);
    assert(!ParseText(Replace("faro.c", "archivo de edici\u00f3n.c"),
                      "/home/Versi\u00f3n de pruebas/FARO.KCC").error);
    assert(!PlanBuild(project, true, plan));
    assert(std::strstr(plan.compile, "\"./archivo de edici\u00f3n.c\""));
    assert(plan.run[0] == '"' && plan.run[1] == '/');
    assert(std::strstr(plan.run, "Versi\u00f3n de pruebas"));
    Reject(Replace("faro.c", "faro.cpp"), "Entry", 5);
    Reject(Replace("faro.c", "../faro.c"), "Entry", 5);
    Reject(Replace("faro.c", "/faro.c"), "Entry", 5);
    Reject(Replace("faro.c", "sub/../faro.c"), "Entry", 5);
    Reject(Replace("faro.c", "sub\\faro.c"), "Entry", 5);
    Reject(Replace("faro.c", "sub//faro.c"), "Entry", 5);
    Reject(Replace("faro.elf", "faro.c"), "Output", 6);
    Reject(Replace("run.cwd=.", "run.cwd=.."), "run.cwd", 7);
    Reject(Replace("faro-src", "faro-src/"), "tree.dir", 8);
    assert(!ParseText(Replace("faro-art.bmp", "asset.long")).error);
    Reject(Replace("faro-art.bmp", "bad?.bmp"), "asset", 10);
    Reject(Replace("Faro de Bruma", std::string(64, 'x').c_str()), "name", 3);
    Reject(Replace("first value", std::string(64, 'x').c_str()), "run.arg", 12);
    Reject(std::string(kManifestMax + 1, ' '), "4096", 0);
    std::string exactly = kValid;
    exactly += "\n#";
    exactly.resize(kManifestMax, 'x');
    assert(!ParseText(exactly).error);

    std::string repeated = minimal;
    for (uint32_t i = 0; i < kMaxDirs; ++i) repeated += "\ntree.dir=d";
    assert(!ParseText(repeated).error);
    assert(ParseText(repeated + "\ntree.dir=again").error);
    repeated = minimal;
    for (uint32_t i = 0; i < kMaxAssets; ++i) repeated += "\nasset=a";
    assert(!ParseText(repeated).error);
    assert(ParseText(repeated + "\nasset=again").error);
    repeated = minimal;
    for (uint32_t i = 0; i < kMaxArgs; ++i) repeated += "\nrun.arg=a";
    assert(!ParseText(repeated).error);
    assert(ParseText(repeated + "\nrun.arg=again").error);

    std::string root;
    for (int i = 0; i < 13; ++i) root += "/12345678";
    assert(!ParseText(minimal, (root + "/X.KCC").c_str()).error);
    const auto too_long = ParseText("format=1\nname=x\nentry=FARO-SRC/A.C\noutput=A.ELF\nrun.cwd=.",
                                    (root + "/X.KCC").c_str());
    assert(too_long.error && too_long.line == 3);
    const auto path_limit = ParseText(minimal, (root + "/12345678.KCC").c_str());
    assert(path_limit.error && path_limit.line == 0);
    assert(ParseText(minimal, "/not/a/../x.kcc").error);
    assert(ParseText(minimal, "relative.kcc").error);

    const std::string ring = "format=1\nname=Ring\nentry=main.c\noutput=main.uelf\n"
                             "run.cwd=.\ntarget=ring3\nrun.arg=two words";
    const char* ring_path = "/home/users/0/demo/project.kcc";
    assert(!ParseText(ring, ring_path).error && project.ring3);
    assert(!PlanBuild(project, true, plan));
    assert(std::strcmp(plan.compile, "kcc-user --project -o ./main.uelf ./main.c") == 0);
    assert(std::strcmp(plan.run, "run-kcc-user /home/users/0/demo/main.uelf \"two words\"") == 0);
    // a home only matters for the shared examples
    assert(!PlanBuild(project, true, plan, "/home/users/7"));
    assert(std::strcmp(plan.output, "/home/users/0/demo/main.uelf") == 0);
    // a Ring 3 example is built into the user's home and run from there
    const std::string example = "format=1\nname=Ceniza\nentry=ceniza.c\noutput=bin/ceniza.uelf\n"
                                "run.cwd=.\ntree.dir=app\ntree.dir=gfx\ntarget=ring3";
    assert(!ParseText(example, "/home/examples/ceniza/ceniza.kcc").error && project.ring3);
    assert(!PlanBuild(project, true, plan, "/home/users/7"));
    assert(std::strcmp(plan.compile, "kcc-user --project -o /home/users/7/ceniza.uelf ./ceniza.c") == 0);
    assert(std::strcmp(plan.run, "run-kcc-user /home/users/7/ceniza.uelf") == 0);
    assert(std::strcmp(plan.output, "/home/users/7/ceniza.uelf") == 0);
    assert(std::strcmp(plan.cwd, "/home/examples/ceniza") == 0);
    assert(!PlanBuild(project, true, plan));            // no home: as written
    assert(std::strcmp(plan.output, "/home/examples/ceniza/bin/ceniza.uelf") == 0);
    assert(ParseText(ring + "\ntarget=legacy", ring_path).error);
    assert(ParseText(std::string(minimal) + "\ntarget=ring3", ring_path).error);
    auto wrong_target = ring;
    wrong_target.replace(wrong_target.find("target=ring3"), 12, "target=legacy");
    assert(ParseText(wrong_target, ring_path).error);
    std::puts("KCC manifest tests passed");
}
