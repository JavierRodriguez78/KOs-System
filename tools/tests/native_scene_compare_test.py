#!/usr/bin/env python3
"""End-to-end tests using the actual CPU renderer, not hand-drawn oracle frames."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

TOOL = Path(__file__).resolve().parents[1] / "native_scene_compare.py"


def run(reference, candidate, status):
    r = subprocess.run([sys.executable, "-B", str(TOOL), str(reference), str(candidate)],
                       check=False, capture_output=True, text=True, timeout=30)
    assert r.returncode == status, (r.returncode, r.stdout, r.stderr)
    report = json.loads(r.stdout)
    assert report["native_gpu_verified"] is False
    assert report["pixel_match"] is (status == 0)
    return report


def main():
    with tempfile.TemporaryDirectory() as root:
        ref, cand = Path(root)/"cpu", Path(root)/"candidate"
        ref.mkdir()
        subprocess.run([sys.argv[1], str(ref)], check=True, timeout=30)
        shutil.copytree(ref, cand)
        assert run(ref, cand, 0)["frames"]["scene"]["pass"]
        scene = ref/"scene.ppm"
        raw = scene.read_bytes()
        header = b"P6\n200 150\n255\n"
        pixels = raw[len(header):]
        assert scene.read_bytes() == (ref/"scene-recreated.ppm").read_bytes()
        # Real alternate frame must not be accepted as a stale first frame.
        for bad_name, replacement in (
            ("scene-alternate", raw),
            ("scene-recreated", (ref/"scene-alternate.ppm").read_bytes()),
            ("scene", header + b"\x10\x18\x28"*30000),
            ("scene", header + bytes(255-v for v in pixels)),
            ("scene", header + b"".join(pixels[i:i+3][::-1] for i in range(0,len(pixels),3))),
        ):
            target = cand/(bad_name+".ppm")
            target.write_bytes(replacement)
            assert not run(ref, cand, 1)["frames"][bad_name]["pass"]
            shutil.copyfile(ref/target.name, target)
        for malformed in (raw[:-1], raw+b"\0", raw.replace(b"200 150",b"201 150",1)):
            (cand/"scene.ppm").write_bytes(malformed)
            run(ref,cand,2)
        (cand/"scene.ppm").unlink()
        run(ref,cand,2)
        (cand/"scene.ppm").symlink_to(scene)
        run(ref,cand,2)
        (cand/"scene.ppm").unlink()
        # ±3 levels must be accepted without spatial matching.
        (cand/"scene.ppm").write_bytes(header + bytes(min(255,v+3) for v in pixels))
        assert run(ref,cand,0)["frames"]["scene"]["candidate_to_cpu"]["moved"] == 0
        # Exact unmatched-pixel budget: six are allowed, seven fail.
        # A white patch in the flat red triangle's interior is neither a
        # channel tolerance match nor a neighbouring color.
        tri = (ref/"triangle.ppm").read_bytes()
        for count, status in ((6, 0), (7, 1)):
            changed = bytearray(tri)
            for x in range(90, 90+count):
                off = len(header) + 3*(100*200+x)
                changed[off:off+3] = b"\xff\xff\xff"
            (cand/"triangle.ppm").write_bytes(changed)
            report = run(ref,cand,status)
            assert report["frames"]["triangle"]["candidate_to_cpu"]["wrong"] == count
        shutil.copyfile(ref/"triangle.ppm", cand/"triangle.ppm")
        # A missing/damaged reference is an error, never a successful GPU result.
        (ref/"scene-recreated.ppm").write_bytes((ref/"scene-alternate.ppm").read_bytes())
        run(ref,cand,2)
    print("native scene CPU oracle and frame comparator: 15 acceptance/rejection cases PASS")


if __name__ == "__main__":
    main()
