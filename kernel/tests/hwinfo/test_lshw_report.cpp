// Host tests of lshw's hardware inventory (#335, kernel/user/lshw_report.h):
// text and JSON for a user and for root, with and without --serials; the
// JSON parses and says what System Info's Hardware tab says; serial numbers
// only for root who asked; errors and partial sections are explained.
#include "inventory_fixture.hpp"
#include <hwinfo/hardware_tab.hpp>
#include "../../user/lshw_report.h"
#include "lshw_json.hpp"
#include <cassert>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

struct Caller {
    const view::Sources* s;
    bool admin;
    bool broken;   // every query fails, as an older kernel without the syscall
};
static int32_t query(kos_hw_record_t* r, void* ctx) {
    const Caller* c = static_cast<const Caller*>(ctx);
    if (c->broken) return KOS_SC_E_OPERATION;
    return view::Query(*c->s, c->admin, *r);
}
static int32_t tab_query(kos_hw_record_t& r, void* ctx) { return query(&r, ctx); }

static int into_string(void* ctx, const char* bytes, unsigned n) {
    static_cast<std::string*>(ctx)->append(bytes, n);
    return 1;
}
static bool has(const std::string& s, const char* needle) { return s.find(needle) != std::string::npos; }
static bool secret(const std::string& s) {
    for (const char* k : kSecrets) if (has(s, k)) return true;
    return false;
}

struct Run { std::string out; int code; };
static Run lshw(Caller& c, bool json, bool serials, unsigned views = LSHW_ALL_VIEWS) {
    static lshw_out_t o;
    Run run;
    lshw_out_init(&o, into_string, &run.out);
    lshw_report_t rep{query, &c, views, serials, 0, 0};
    run.code = json ? lshw_json(&rep, &o) : lshw_text(&rep, &o);
    assert(!o.failed);
    return run;
}

static void text_for_user() {
    World w;
    Caller c{&w.s, false, false};
    Run r = lshw(c, false, false);
    assert(r.code == LSHW_EXIT_OK && !secret(r.out));
    for (unsigned v = 0; v < KOS_HW_VIEWS; ++v) {
        std::string head = std::string("== ") + kos_hw_view_name(v) + " ==";
        assert(has(r.out, head.c_str()));
    }
    assert(has(r.out, "  Serial number: hidden (administrator only)"));
    assert(has(r.out, "  Identifiers: hidden: only root can read them"));
    assert(has(r.out, "  Source: SMBIOS"));
    assert(!has(r.out, "reveal"));
    // --serials from a user: still hidden, said so, exit 3
    r = lshw(c, false, true);
    assert(r.code == LSHW_EXIT_DENIED && !secret(r.out));
    assert(has(r.out, "lshw: serial numbers and UUIDs withheld: only root can read them"));
    puts("text for an ordinary user: PASS");
}

static void text_for_root() {
    World w;
    Caller c{&w.s, true, false};
    Run r = lshw(c, false, false);
    assert(r.code == LSHW_EXIT_OK && !secret(r.out));
    assert(has(r.out, "  Serial number: hidden (lshw --serials shows it)"));
    assert(has(r.out, "  Identifiers: hidden: lshw --serials shows them"));
    r = lshw(c, false, true);
    assert(r.code == LSHW_EXIT_OK);
    for (const char* k : kSecrets) assert(has(r.out, k));
    assert(has(r.out, "  Identifiers: shown (asked for with --serials)"));
    assert(!has(r.out, "withheld"));
    // One view only
    r = lshw(c, false, false, 1u << KOS_HW_VIEW_PCI);
    assert(has(r.out, "== PCI ==") && !has(r.out, "== Computer ==") && !has(r.out, "Serial number"));
    puts("text for root: PASS");
}

// The JSON's label/value pairs are the tab's lines, view by view.
static void json_matches_the_tab(bool admin, bool serials) {
    World w;
    Caller c{&w.s, admin, false};
    using namespace kos::hwinfo::tab;
    static Lines lines;
    for (unsigned v = 0; v < KOS_HW_VIEWS; ++v) {
        Run r = lshw(c, true, serials, 1u << v);
        Json j{r.out};
        assert(j.parse());
        Build(tab_query, &c, View(v), serials, lines);
        std::vector<std::pair<std::string, std::string>> tab;
        for (uint32_t i = 0; i < lines.count; ++i) {
            std::string line = lines.text[i];
            size_t t = line.find('\t');
            if (t == std::string::npos) continue;                   // a heading
            std::string label = line.substr(0, t), value = line.substr(t + 1);
            if (label == "Source" || label == "Status" || label == "Identifiers") continue;
            label.erase(0, label.find_first_not_of(' '));
            if (value == KOS_HW_HIDDEN_REVEAL) value = "hidden (lshw --serials shows it)";
            tab.emplace_back(label, value);
        }
        assert(tab == j.fields);
        assert(serials && admin ? true : !secret(r.out));
    }
}

static void json() {
    json_matches_the_tab(false, false);
    json_matches_the_tab(false, true);
    json_matches_the_tab(true, false);
    json_matches_the_tab(true, true);
    World w;
    Caller user{&w.s, false, false}, root{&w.s, true, false};
    Run r = lshw(user, true, true);
    assert(r.code == LSHW_EXIT_DENIED && Json(r.out).parse() && !secret(r.out));
    assert(has(r.out, "\"caller\":\"user\"") && has(r.out, "\"serials_requested\":true"));
    assert(has(r.out, "\"warning\":\"serial numbers and UUIDs withheld: only root can read them\""));
    assert(has(r.out, "\"identifiers\":\"hidden: only root can read them\""));
    r = lshw(root, true, false);
    assert(r.code == LSHW_EXIT_OK && Json(r.out).parse() && !secret(r.out));
    assert(has(r.out, "\"caller\":\"administrator\"") && has(r.out, "\"warning\":null"));
    assert(has(r.out, "\"sources\":[\"SMBIOS\"]"));
    puts("JSON parses and matches the Hardware tab: PASS");
}

static void partial_and_errors() {
    World w;
    w.result = smbios::Result{};          // no SMBIOS table, no disk
    w.result.status = smbios::Status::Missing;
    w.s.inventory = nullptr;
    w.fw = smbios::FirmwareInfo{};
    w.disks = disk::Inventory{};
    Caller c{&w.s, false, false};
    Run r = lshw(c, false, false);
    assert(r.code == LSHW_EXIT_OK);
    assert(has(r.out, "== Memory ==\n  Status: not available: the firmware has no SMBIOS table"));
    assert(has(r.out, "  Status: partial: see the fields marked not verified"));
    assert(has(r.out, "  Status: no disk answered on the ATA ports this driver reads"));
    r = lshw(c, true, false);
    Json j{r.out};
    assert(j.parse() && has(r.out, "\"reason\":\"not available"));
    // No inventory at all
    Caller broken{&w.s, false, true};
    r = lshw(broken, false, false);
    assert(r.code == LSHW_EXIT_UNAVAILABLE && has(r.out, "Hardware inventory: not available from the kernel (error "));
    r = lshw(broken, true, false);
    assert(r.code == LSHW_EXIT_UNAVAILABLE && Json(r.out).parse() && has(r.out, "\"error\":"));
    // A firmware string with quotes, a backslash and bytes outside ASCII stays valid JSON
    World odd;
    strcpy(odd.inv.system.manufacturer.value, "Q\"E\\M\x01U \xc3\xa9");
    Caller oc{&odd.s, false, false};
    r = lshw(oc, true, false, 1u << KOS_HW_VIEW_COMPUTER);
    Json oj{r.out};
    assert(oj.parse() && oj.fields[0].second == "Q\"E\\M\x01U \xc3\xa9");
    // A failing console
    static lshw_out_t o;
    lshw_out_init(&o, [](void*, const char*, unsigned) { return 0; }, nullptr);
    lshw_report_t rep{query, &c, LSHW_ALL_VIEWS, 0, 0, 0};
    lshw_text(&rep, &o);
    assert(o.failed);
    puts("partial sources and errors: PASS");
}

// Plain lshw: a line per view, never asking for an identifier
static int32_t no_ids_query(kos_hw_record_t* r, void* ctx) {
    assert(!(r->flags & KOS_HW_WANT_IDENTIFIERS));
    return query(r, ctx);
}
static void overview() {
    World w;
    Caller c{&w.s, true, false};
    static lshw_out_t o;
    std::string out;
    lshw_out_init(&o, into_string, &out);
    lshw_report_t rep{no_ids_query, &c, LSHW_ALL_VIEWS, 0, 0, 0};
    assert(lshw_overview(&rep, &o) == LSHW_EXIT_OK && !secret(out));
    assert(has(out, "  Computer: KOs Labs Test PC\n"));
    assert(has(out, "  Board: KOs Labs KB-1\n"));
    assert(has(out, "  BIOS/UEFI: SeaBIOS 1.16.3; BIOS boot\n"));
    assert(has(out, "  Memory: 3 slots, 1 module (8.0 GiB), 1 empty\n"));
    assert(has(out, "  Disks: 2 drives, 1 volume, 1 controller not read\n"));
    assert(has(out, "  PCI: 2 functions, 1 with a driver\n"));
    // Without SMBIOS: the reasons, as in the views
    w.result = smbios::Result{};
    w.result.status = smbios::Status::Missing;
    w.s.inventory = nullptr;
    out.clear();
    assert(lshw_overview(&rep, &o) == LSHW_EXIT_OK);
    assert(has(out, "  Computer: not available: the firmware has no SMBIOS table\n"));
    assert(has(out, "  Memory: not available: the firmware has no SMBIOS table\n"));
    Caller broken{&w.s, false, true};
    rep.ctx = &broken;
    out.clear();
    assert(lshw_overview(&rep, &o) == LSHW_EXIT_UNAVAILABLE && has(out, "not available from the kernel"));
    puts("overview: PASS");
}

static void section_list() {
    unsigned views;
    int cpu;
    const char* bad = nullptr;
    assert(lshw_parse_sections("disks,pci", &views, &cpu, &bad) && !cpu &&
           views == ((1u << KOS_HW_VIEW_DISKS) | (1u << KOS_HW_VIEW_PCI)));
    assert(lshw_parse_sections("cpu", &views, &cpu, &bad) && cpu && !views);
    assert(lshw_parse_sections("all", &views, &cpu, &bad) && cpu && views == LSHW_ALL_VIEWS);
    assert(lshw_parse_sections("firmware,,", &views, &cpu, &bad) && views == 1u << KOS_HW_VIEW_FIRMWARE);
    bad = nullptr;
    assert(!lshw_parse_sections("memory,disk", &views, &cpu, &bad) && bad && !strcmp(bad, "disk"));
    bad = nullptr;
    assert(!lshw_parse_sections("pcix", &views, &cpu, &bad) && bad);
    bad = nullptr;
    assert(!lshw_parse_sections("", &views, &cpu, &bad) && !bad);
    puts("section list: PASS");
}

int main() {
    text_for_user();
    text_for_root();
    json();
    partial_and_errors();
    overview();
    section_list();
    puts("lshw report: all tests passed");
}
