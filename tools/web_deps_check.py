#!/usr/bin/env python3
"""Check KOs's vendored web and network dependencies against their inventory (#173).

kernel/vendor/web-dependencies.json lists each third-party input: version,
upstream, licence, the SHA-256 of every vendored file (or of a whole tree)
and the build tools that pin the same digest. This script, offline:

  * recomputes every digest and the licence files' digests;
  * checks that each pin file still names the inventory's digest or archive;
  * checks that every directory of kernel/vendor is in the inventory;
  * checks that UPSTREAM.md names the version's digest;
  * checks that kernel/docs/browser-maintenance.md carries the current table.

    python3 tools/web_deps_check.py              # check (CI)
    python3 tools/web_deps_check.py --table      # print the Markdown table
    python3 tools/web_deps_check.py --write-doc  # refresh the table in the doc
    python3 tools/web_deps_check.py --due [DATE] # reviews older than review_days
    python3 tools/web_deps_check.py --tree DIR   # digest of a vendored tree

--due only reports: the review schedule must not fail an offline build.
"""
import argparse
import datetime
import hashlib
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
INVENTORY = ROOT / "kernel/vendor/web-dependencies.json"
DOC = ROOT / "kernel/docs/browser-maintenance.md"
BEGIN, END = "<!-- web-dependencies:begin -->", "<!-- web-dependencies:end -->"


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def tree_digest(directory):
    """SHA-256 over "relative/path NUL file-digest LF" for every file, sorted."""
    h = hashlib.sha256()
    for f in sorted(p for p in directory.rglob("*") if p.is_file()):
        h.update(f.relative_to(directory).as_posix().encode() + b"\0" + sha256(f).encode() + b"\n")
    return h.hexdigest()


def table(inv):
    rows = ["| Component | Version | Licence | Used for | Reviewed |", "|---|---|---|---|---|"]
    for d in inv["dependencies"]:
        rows.append(f"| [{d['name']}]({d['upstream']}) | {d['version']} | {d['license']} | {d['role']} | {d['reviewed']} |")
    rows.append("")
    rows.append("Test-only inputs (downloaded and checked against their SHA-256; never in the image):")
    rows.append("")
    rows.append("| Input | Version | Licence | Used for |")
    rows.append("|---|---|---|---|")
    for t in inv["test_inputs"]:
        rows.append(f"| [{t['name']}]({t['upstream']}) | {t['version']} | {t['license']} | {t['role']} |")
    return "\n".join(rows)


def check(inv):
    errors = []
    listed = set()
    for d in inv["dependencies"]:
        name = d["name"]
        tokens = []
        for rel, digest in d.get("files", {}).items():
            p = ROOT / rel
            listed.add(Path(rel).parts[2])
            tokens += [digest, p.name]
            if not p.is_file():
                errors.append(f"{name}: missing {rel}")
            elif sha256(p) != digest:
                errors.append(f"{name}: {rel} has SHA-256 {sha256(p)}, inventory says {digest}")
        for rel, digest in d.get("tree", {}).items():
            p = ROOT / rel
            listed.add(Path(rel).parts[2])
            if not p.is_dir():
                errors.append(f"{name}: missing tree {rel}")
            elif tree_digest(p) != digest:
                errors.append(f"{name}: tree {rel} digest {tree_digest(p)}, inventory says {digest} "
                              "(a vendored file changed: review it, then update the inventory)")
        lic = ROOT / d["license_file"]
        if not lic.is_file():
            errors.append(f"{name}: licence file {d['license_file']} missing")
        elif d.get("license_sha256") and sha256(lic) != d["license_sha256"]:
            errors.append(f"{name}: licence file {d['license_file']} changed")
        prov = ROOT / d["provenance"]
        if not prov.is_file():
            errors.append(f"{name}: provenance {d['provenance']} missing")
        else:
            text = prov.read_text(encoding="utf-8")
            for digest in d.get("files", {}).values():
                if digest not in text:
                    errors.append(f"{name}: {d['provenance']} does not name {digest[:16]}...")
        for pin in d["pins"]:
            p = ROOT / pin
            if not p.is_file():
                errors.append(f"{name}: pin file {pin} missing")
            elif not any(t in p.read_text(encoding="utf-8") for t in tokens):
                errors.append(f"{name}: {pin} names neither the inventory's digest nor its archive")
        for k in ("reviewed",):
            try:
                datetime.date.fromisoformat(d[k])
            except (KeyError, ValueError):
                errors.append(f"{name}: '{k}' must be an ISO date")
    for t in inv["test_inputs"]:
        for pin in t["pins"]:
            p = ROOT / pin
            if not p.is_file():
                errors.append(f"{t['name']}: pin file {pin} missing")
                continue
            text = p.read_text(encoding="utf-8")
            if t["sha256"] not in text and t["version"] not in text:
                errors.append(f"{t['name']}: {pin} names neither {t['sha256'][:16]}... nor {t['version']}")
    for sub in sorted(p.name for p in (ROOT / "kernel/vendor").iterdir() if p.is_dir()):
        if sub not in listed:
            errors.append(f"kernel/vendor/{sub} is not in {INVENTORY.relative_to(ROOT)}")
    if not DOC.is_file():
        errors.append(f"{DOC.relative_to(ROOT)} missing")
    else:
        doc = DOC.read_text(encoding="utf-8")
        if BEGIN not in doc or END not in doc:
            errors.append(f"{DOC.relative_to(ROOT)}: table markers missing")
        elif doc.split(BEGIN, 1)[1].split(END, 1)[0].strip() != table(inv).strip():
            errors.append(f"{DOC.relative_to(ROOT)}: table out of date (run tools/web_deps_check.py --write-doc)")
    return errors


def due(inv, today):
    days = inv["review_days"]
    late = []
    for d in inv["dependencies"]:
        age = (today - datetime.date.fromisoformat(d["reviewed"])).days
        if age > days:
            late.append(f"{d['name']} {d['version']}: last reviewed {d['reviewed']} ({age} days); advisories: {d['advisories']}")
    return late


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--table", action="store_true")
    ap.add_argument("--write-doc", action="store_true")
    ap.add_argument("--due", nargs="?", const="today", metavar="DATE")
    ap.add_argument("--tree", type=Path)
    a = ap.parse_args()
    inv = json.loads(INVENTORY.read_text(encoding="utf-8"))
    if a.tree:
        print(tree_digest(a.tree.resolve()))
        return 0
    if a.table:
        print(table(inv))
        return 0
    if a.write_doc:
        doc = DOC.read_text(encoding="utf-8")
        head, rest = doc.split(BEGIN, 1)
        tail = rest.split(END, 1)[1]
        DOC.write_text(f"{head}{BEGIN}\n{table(inv)}\n{END}{tail}", encoding="utf-8")
        return 0
    if a.due:
        today = datetime.date.today() if a.due == "today" else datetime.date.fromisoformat(a.due)
        late = due(inv, today)
        for line in late:
            print(f"REVIEW DUE {line}")
        print(f"{len(late)} dependency review(s) due")
        return 0
    errors = check(inv)
    for e in errors:
        print(f"FAIL {e}")
    n = len(inv["dependencies"]) + len(inv["test_inputs"])
    print(f"web dependencies: {n} entries, {len(errors)} problem(s)")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
