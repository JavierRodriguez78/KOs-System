#!/usr/bin/env python3
# Exercise the actual text-shell command on disposable QEMU disks.
from contextlib import ExitStack
import json
import os
import re
import struct
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from qemu_accel import selected as selected_accel
from account_test_helpers import create_account, switch_account
from context_menu_test import wait
from ring3_trace_fixture import trace_fixture
import kos_keys


from ci_phase import begin, end, measured

def trace_after_command(display, command, marker, require_prompt=False):
    """Match only the output of the exact latest command, not scrollback."""
    prompt = "root@kos:/#"
    prefix = f"{prompt} {command}\n"
    if prefix not in display:
        return False
    output = display.rsplit(prefix, 1)[-1]
    if marker not in output:
        return False
    if require_prompt:
        rows = output.rstrip().splitlines()
        return bool(rows) and rows[-1] == prompt
    return True


@measured("test", "ring3-runuser")
def run(iso, seed, cpus, io=False, net=False, adapter=False, isolated_elf=None, fresh_home=False, mutate=False, system=False, monitor=False, memory=False, fpu=False, smpbench=False, hardware=False, ping=False, trace=False, examples=False, legacy_trace=False, sshd_catalog=None, clear_shell=False, user_dns=False, dns_seed_mode=None, trace_invalid=None):
    with ExitStack() as cleanup:
        directory = cleanup.enter_context(tempfile.TemporaryDirectory(prefix="kos-runuser-"))
        work = Path(directory)
        disk, serial, qmp, dump = (work / name for name in ("disk.img", "serial.log", "qmp.sock", "vga.bin"))
        shutil.copyfile(seed, disk)
        if trace:
            trace_image = subprocess.check_output(["mtype", "-i", str(disk), "::/bin/traceroute.uelf"])
            assert trace_image[:7] == b"\x7fELF\x01\x01\x01"
            for retired in ("traceroute.elf", "tracerou.elf", "tracerouter.uelf"):
                check = subprocess.run(["mdir", "-i", str(disk), "::/bin/" + retired], capture_output=True)
                assert check.returncode != 0, f"duplicate traceroute: {retired}"
            if trace_invalid == "missing":
                subprocess.run(["mdel", "-i", str(disk), "::/bin/traceroute.uelf"], check=True)
            elif trace_invalid == "foreign":
                # Even a different real ELF cannot hold the trace capability.
                other = work / "foreign.uelf"
                other.write_bytes(subprocess.check_output(["mtype", "-i", str(disk), "::/bin/echo.elf"]))
                subprocess.run(["mcopy", "-o", "-i", str(disk), str(other), "::/bin/traceroute.uelf"], check=True)
            else:
                for folder in ("::/home/users", "::/home/users/0"):
                    if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                        subprocess.run(["mmd", "-i", str(disk), folder], check=True)
                copy = work / "traceroute.uelf"
                copy.write_bytes(trace_image)
                subprocess.run(["mcopy", "-i", str(disk), str(copy), "::/home/users/0/traceroute.uelf"], check=True)
        if legacy_trace or io:
            # New images contain no duplicate names or retired binaries.
            listing_image = subprocess.check_output(["mtype", "-i", str(disk), "::/bin/ls.uelf"])
            assert listing_image[:7] == b"\x7fELF\x01\x01\x01" and listing_image[16:20] == b"\x02\0\x03\0"
            for name in ("ls.elf", "dir.elf", "dir.uelf", "clear.elf", "cls.elf", "hello.elf", "neofetch.elf"):
                assert subprocess.run(["mdir", "-i", str(disk), "::/bin/" + name], capture_output=True).returncode
            # A benign retired binary represents an upgraded disk.
            old = work / "alias.elf"
            old.write_bytes(subprocess.check_output(["mtype", "-i", str(disk), "::/bin/echo.elf"]))
            for name in ("ls.elf", "dir.elf", "clear.elf", "cls.elf", "hello.elf", "neofetch.elf"):
                subprocess.run(["mcopy", "-i", str(disk), str(old), "::/bin/" + name], check=True)
        if legacy_trace:
            # Even with a historical disk, the old executable must not run.
            legacy = work / "traceroute.elf"
            legacy.write_bytes(subprocess.check_output(["mtype", "-i", str(disk), "::/bin/echo.elf"]))
            subprocess.run(["mcopy", "-i", str(disk), str(legacy), "::/bin/"], check=True)
        if io or mutate:
            for folder in ("::/home/users", "::/home/users/0", "::/home/users/21"):
                subprocess.run(["mmd", "-i", str(disk), folder], check=True)
        if io:
            fixture = work / "fixture.txt"
            fixture.write_bytes(b"ring3fixture\n")
            for path in ("::/home/examples/Nice Name.txt", "::/home/users/0/readonly.txt",
                         "::/home/users/21/private.txt"):
                subprocess.run(["mcopy", "-i", str(disk), str(fixture), path], check=True)
            subprocess.run(["mattrib", "+r", "-i", str(disk), "::/home/users/0/readonly.txt"], check=True)
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(fixture),
                            "::/etc/root-list.txt"], check=True)
            subprocess.run(["mmd", "-i", str(disk), "::/home/examples/listing"], check=True)
            fixture.write_bytes(b"direct output\r\n")
            paths = ["::/home/examples/Direct Name.txt", "::/home/examples/Hidden Leaf.txt"]
            paths += [f"::/home/examples/listing/Entry {i:02} with a long name.txt" for i in range(65)]
            paths += ["::/home/examples/listing/Last entry checkpoint.txt"]
            for path in paths:
                subprocess.run(["mcopy", "-i", str(disk), str(fixture), path], check=True)
            subprocess.run(["mattrib", "+h", "-i", str(disk), "::/home/examples/Hidden Leaf.txt"], check=True)
        if mutate:
            # Mutators run only on a fresh copy of the FAT32 fixture.
            for folder in ("target", "folder before", "empty folder"):
                subprocess.run(["mmd", "-i", str(disk), f"::/home/users/0/{folder}"], check=True)
            payload = work / "mutation.txt"
            fixture_files = {
                "0/From Leaf.txt": b"move fixture\n",
                "0/Keep Leaf.txt": b"do not replace\n",
                "0/Drop Leaf.txt": b"delete fixture\n",
                "0/Drop Second.txt": b"delete second fixture\n",
                "0/Protected.txt": b"protected fixture\n",
                "0/folder before/child.txt": b"inside the renamed directory\n",
                "21/Other User.txt": b"other user's fixture\n",
            }
            for rel, contents in fixture_files.items():
                payload.write_bytes(contents)
                subprocess.run(["mcopy", "-i", str(disk), str(payload), f"::/home/users/{rel}"],
                               check=True)
            subprocess.run(["mattrib", "+r", "-i", str(disk), "::/home/users/0/Protected.txt"],
                           check=True)
        if sshd_catalog:
            # Packaging must omit the former entry. A benign legacy ELF at
            # that old path simulates an upgraded disk without running it.
            check = subprocess.run(["mdir", "-i", str(disk), "::/bin/sshd.elf"], capture_output=True)
            assert check.returncode != 0 and b"not found" in check.stderr.lower(), check
            old = work / "sshd.elf"
            old.write_bytes(subprocess.check_output(["mtype", "-i", str(disk), "::/bin/echo.elf"]))
            subprocess.run(["mcopy", "-i", str(disk), str(old), "::/bin/sshd.elf"], check=True)
        if isolated_elf:
            for folder in ("::/home/users", "::/home/users/0"):
                if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                    subprocess.run(["mmd", "-i", str(disk), folder], check=True)
            signed = work / "demo.uelf"
            image = bytearray(isolated_elf.read_bytes())
            assert image.startswith(b"\x7fELF")
            struct.pack_into("<I", image, 36, 0x4B4F5301)
            signed.write_bytes(image)
            subprocess.run(["mcopy", "-i", str(disk), str(signed), "::/home/users/0/demo.uelf"], check=True)
            # Known benign legacy command renamed to .uelf: no execution by extension.
            legacy = work / "bad.uelf"
            legacy.write_bytes(subprocess.check_output(["mtype", "-i", str(disk), "::/bin/echo.elf"]))
            subprocess.run(["mcopy", "-i", str(disk), str(legacy), "::/home/users/0/bad.uelf"], check=True)
            legacy_init = work / "init.elf"
            legacy_init.write_bytes(legacy.read_bytes())
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(legacy_init), "::/bin/init.elf"], check=True)
        nic = "user,model=e1000,restrict=on,mac=52:54:00:12:34:56" if adapter else "none"
        if adapter:
            static = work / "network.cfg"
            static.write_text(
                "ifname=eth0\nmode=static\nip=10.0.2.77\nmask=255.255.255.0\n"
                "gateway=10.0.2.2\ndns=" + ("10.0.2.2" if trace or ping or user_dns else "10.0.2.3") + "\n", encoding="ascii")
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(static), "::/etc/network.cfg"], check=True)
            installed = subprocess.check_output(["mtype", "-i", str(disk), "::/etc/network.cfg"])
            if installed != static.read_bytes():
                raise RuntimeError("The QEMU disk does not contain the expected static network fixture")
        dns_queries = []
        pair_begin = None
        pair_names = {b"\x05route\x04test", b"\x07missing\x04test", b"\x04slow\x04test"}

        def dns_pair_gate(_question):
            if pair_begin is None:
                return True
            return pair_names <= {q.split(b"\0", 1)[0] for q in dns_queries[pair_begin:]}

        fd, observed_hops = (cleanup.enter_context(trace_fixture(
            ping=ping, dns_queries=dns_queries if ping or user_dns or trace else None,
            dns_reply_gate=dns_pair_gate if user_dns else None))
                             if (trace or ping or user_dns) and adapter else (None, []))
        network = (["-netdev", f"socket,id=trace,fd={fd}", "-device",
                    "e1000,netdev=trace,mac=52:54:00:12:34:56"] if fd is not None else ["-nic", nic])
        drive = f"file={disk},format=raw,if=ide"
        # Opt-in way to reproduce slow PIO reads in the network case on a
        # disposable disk. Keep the same static address and assertions.
        slow_read = int(os.environ.get("KOS_TEST_ATA_READ_IOPS", "0")) if adapter else 0
        slow_write = int(os.environ.get("KOS_TEST_ATA_WRITE_IOPS", "0")) if adapter else 0
        if slow_read < 0 or slow_write < 0:
            raise ValueError("KOS_TEST_ATA_*_IOPS must be non-negative")
        if slow_read or slow_write:
            drive += ",id=kos-test-disk,cache=writethrough"
            if slow_read:
                drive += f",iops_rd={slow_read}"
            if slow_write:
                drive += f",iops_wr={slow_write}"
        boot_start = begin("boot", "ring3-runuser")
        with subprocess.Popen([
            "qemu-system-i386", "-accel", selected_accel(), "-m", "256", "-smp", str(cpus),
            "-boot", "d", "-cdrom", str(iso), "-drive", drive,
            "-display", "none", "-monitor", "none",
            "-serial", f"file:{serial}", "-qmp", f"unix:{qmp},server=on,wait=off", "-no-reboot",
        ] + network + (["-cpu", "max,rdseed=on,hypervisor=on"] if dns_seed_mode else [])
          + (["-rtc", "base=2024-02-29T13:14:00,clock=vm"] if system else []),
              pass_fds=(fd,) if fd is not None else ()) as vm:
            try:
                wait(qmp.exists, "QMP socket")
                with socket.socket(socket.AF_UNIX) as sock:
                    sock.settimeout(8)
                    sock.connect(str(qmp))
                    with sock.makefile("rwb") as stream:
                        json.loads(stream.readline())

                        def q(name, **args):
                            stream.write(json.dumps({"execute": name, "arguments": args}).encode() + b"\n")
                            stream.flush()
                            while True:
                                data = stream.readline()
                                if not data:
                                    raise RuntimeError("QMP disconnected")
                                result = json.loads(data)
                                if "error" in result:
                                    raise RuntimeError(result["error"])
                                if "return" in result:
                                    return result["return"]

                        def key(*names):
                            q("send-key", keys=[{"type": "qcode", "data": k} for k in names],
                              **{"hold-time": 45})
                            time.sleep(0.17 if examples else 0.115)

                        def command(text):
                            for c in text:
                                key(*kos_keys.keys(c))
                            key("ret")

                        def screen():
                            q("pmemsave", val=0xB8000, size=4000, filename=str(dump))
                            raw = dump.read_bytes()[::2]
                            return "\n".join(raw[i:i + 80].decode("ascii", "replace").rstrip(" \0")
                                             for i in range(0, len(raw), 80))

                        def visible(fragment, seconds=25):
                            try:
                                wait(lambda: fragment in screen(), fragment, seconds)
                            except RuntimeError:
                                print(screen(), file=sys.stderr)
                                raise

                        q("qmp_capabilities")
                        time.sleep(2.5)
                        for k in (("down",) * (4 if legacy_trace else 2) + ("ret",)):
                            key(k)
                        wait(lambda: serial.exists() and "Starting text shell" in serial.read_text(errors="replace"),
                             "text-mode boot", 180 if slow_read or slow_write else 45)
                        # DNS tests are not allowed to silently fall back to
                        # DHCP/defaults when the disk fixture was not read.
                        if user_dns and adapter:
                            boot_log = serial.read_text(errors="replace")
                            required = ("net.mode: static", "net.ip: 10.0.2.77", "net.dns: 10.0.2.2")
                            if any(marker not in boot_log for marker in required):
                                raise RuntimeError("DNS fixture boot did not apply the static disk configuration")
                            if slow_read or slow_write:
                                if "ATA: timed out" in boot_log or "ATA: previous command still busy" in boot_log:
                                    raise RuntimeError("ATA timeout during the slow-disk boot")
                                # Stress only the boot/configuration failure. At two
                                # reads/sec loading the test ELF itself can exceed
                                # the DNS watchdog before any DNS packet exists.
                                # Restore ordinary disk throughput; don't extend
                                # or relax any DNS command/packet assertions.
                                q("block_set_io_throttle", device="kos-test-disk",
                                  bps=0, bps_rd=0, bps_wr=0, iops=0, iops_rd=0, iops_wr=0)
                                print("DNS slow-disk boot: static fixture preserved, no ATA timeout",flush=True)
                        time.sleep(0.8)
                        command("root")
                        command("root")
                        visible("root@kos:")
                        end("boot", "ring3-runuser", boot_start)
                        if examples:
                            command("kcursers_demo")
                            visible("Pulsa Q o Intro.")
                            key("q")
                            visible("kcursers: fin")
                            command("kcursers_demo.elf")
                            visible("kcursers_demo.elf: command not found")
                            command("mkdir -p /home/users/0/console")
                            visible("root@kos:/#")
                            command("cd /home/examples")
                            for name in ("hola", "primos", "adivina", "agenda", "kcursers_demo"):
                                command(f"kcc-user --project -o /home/users/0/console/{name}.uelf ./{name}.c")
                                visible(f"kcc: /home/users/0/console/{name}.uelf (", 60)
                                wait(lambda: screen().rstrip().splitlines()[-1] == "root@kos:/home/examples#",
                                     f"kcc-user returns to prompt for {name}")
                                time.sleep(0.35)
                            command("run-kcc-user /home/users/0/console/agenda.uelf")
                            visible("ejecuta desde tu carpeta privada")
                            command("cd /home/users/0/console")
                            command("./hola.uelf uno dos")
                            visible("argumento 2: dos")
                            command("./primos.uelf 100")
                            visible("25 primos hasta 100")
                            command("./primos.uelf 9999999999")
                            visible("Uso: primos.uelf")
                            command("./agenda.uelf")
                            visible("Contactos anadidos a agenda.txt")
                            command("cat agenda.txt")
                            wait(lambda: "Ana 611222333\nLuis 622333444\nMarta 600111222" in
                                 screen().rsplit("cat agenda.txt", 1)[-1],
                                 "sorted private agenda on disk")
                            command("./adivina.uelf")
                            visible("Tu intento:")
                            command("101")
                            visible("Escribe un numero del 1 al 100.")
                            command("0")
                            command("q")
                            visible("Hasta luego.")
                            command("./kcursers_demo.uelf")
                            visible("Pulsa Q o Intro.")
                            key("ret")
                            visible("kcursers: fin")
                            command("echo shell-ready")
                            visible("\nshell-ready\n")
                            command("cd /")
                            visible("\nroot@kos:/#")
                        if system:
                            command("date")
                            visible("\n2024-02-29 13:")
                            command("date -u '+%F %% %Y'")
                            visible("\n2024-02-29 % 2024\n")
                            command("date --set")
                            visible("date: unsupported option")
                            command("free")
                            visible("Kernel heap (bytes):")
                            visible(" mapped, ")
                            report = screen()
                            total, used, idle = map(int, re.search(
                                r"Mem: (\d+) total, (\d+) used, (\d+) free", report).groups())
                            assert total > 0 and idle > 0 and used > 0 and total == used + idle
                            mapped, in_use = map(int, re.search(
                                r"Heap: (\d+) mapped, (\d+) used", report).groups())
                            assert 0 < in_use <= mapped
                            command("free -h")
                            visible("Usage: free")
                            command("date.elf")
                            visible("Ring 0 programs are disabled")
                        if smpbench:
                            command("smpbench 50001")
                            visible(f"smpbench (Ring 3): primes below 50001, {cpus} CPUs online")
                            visible("Serial: 5133 primes,")
                            if cpus > 1:
                                visible(f"Parallel: 5133 primes, {min(cpus, 4)} worker CPUs,")
                                visible("Matched;")
                            else:
                                visible("Parallel comparison needs at least 2 workers.")
                            command("smpbench 1001 -t 1")
                            visible("Serial: 168 primes,")
                            command("smpbench -s 30")
                            visible("up to 4 online CPUs; no stress mode.")
                            command("smpbench 429496729600")
                            wait(lambda: "Usage: smpbench" in screen().rsplit("smpbench 429496729600", 1)[-1],
                                 "reject overflowing prime bound before launching workers")
                            command("smpbench.elf")
                            visible("Ring 0 programs are disabled")
                        if fpu:
                            command("fputest")
                            visible("fputest: OK (Ring 3, 8 sleeps, 4 x87 rounding modes)")
                            command("fputest --help")
                            visible("no worker threads.")
                            command("fputest 16 30")
                            wait(lambda: "finished with code 1" in screen().rsplit("fputest 16 30", 1)[-1],
                                 "reject legacy worker and duration arguments")
                            command("fputest.elf")
                            visible("Ring 0 programs are disabled")
                        if memory:
                            command("memtest")
                            visible("memtest: OK (Ring 3, private page crossing)")
                            for check in ("memset", "memcpy", "memcmp", "memchr",
                                          "memmove backward", "memmove forward"):
                                assert f"{check} OK" in screen(), screen()
                            command("memtest --help")
                            visible("Tests private buffers, not physical RAM.")
                            command("memtest 4294967295")
                            wait(lambda: screen().rsplit("memtest 4294967295", 1)[-1].find("Usage: memtest") >= 0,
                                 "reject user-supplied count")
                            command("memtest.elf")
                            visible("Ring 0 programs are disabled")
                        if monitor:
                            command("echo beforetop")
                            visible("beforetop")
                            command("top")
                            visible("KOs top | Ring 3 | read-only")
                            visible("CPU0")
                            if cpus > 1:
                                visible(f"CPU{cpus - 1}")
                            visible("Mem [")
                            visible("Sort: CPU")
                            key("f6")
                            visible("Sort: PID")
                            key("f4")
                            for c in "zznoprocs":
                                key(c)
                            key("ret")
                            visible("No matching processes")
                            key("esc")
                            visible("Own processes: 1")
                            key("f1")
                            visible("Only processes owned by your UID")
                            key("f10")
                            wait(lambda: "KOs top | Ring 3" not in screen() and "beforetop" in screen(),
                                 "VGA monitor exit restores the shell and its prior output")
                            command("top")
                            visible("KOs top | Ring 3")
                            key("ctrl", "c")
                            visible("stopped (Ctrl+C)")
                            assert "KOs top | Ring 3" not in screen()
                            command("top -n 2 -d 1")
                            visible("Own Ring 3 processes | sample 2")
                            wait(lambda: re.search(r"\n2\d{9} +\d+ +\d+ +(?:any|mig|\d+) +running +top\n",
                                                   screen().rsplit("sample 2", 1)[-1]),
                                 "numeric CPU delta for the isolated process", 12)
                            command("process_monitor_app -n 1")
                            visible("running    process_monitor_app")
                            command("top -n 30")
                            wait(lambda: "sample 1" in screen().rsplit("top -n 30", 1)[-1],
                                 "interactive monitor started")
                            key("q")
                            visible("top: stopped")
                            command("top.elf")
                            visible("Ring 0 programs are disabled")
                        if clear_shell:
                            command("echo beforeclear")
                            visible("beforeclear")
                            command("clear unexpected")
                            visible("Usage: clear")
                            assert "beforeclear" in screen()
                            for alias in ("clear", "cls"):
                                command(alias)
                                wait(lambda: screen().startswith("root@kos:") and
                                     "beforeclear" not in screen() and "Usage: clear" not in screen(),
                                     f"{alias} clears the screen and redraws the prompt at the top")
                                key("pgup")
                                assert "beforeclear" not in screen(), "old scrollback remains after clearing"
                                command("echo beforeclear")
                                visible("beforeclear")
                            command("clear.elf")
                            visible("Ring 0 programs are disabled")
                            q("quit")
                            vm.wait(timeout=8)
                            print(f"Protected clear ({cpus} vCPU): PASS (clear/cls built-ins; legacy ELF still blocked)")
                            return
                        if legacy_trace:
                            assert "Execution mode: LEGACY" in serial.read_text(errors="replace")
                            command("traceroute -m 1 127.0.0.1")
                            visible("traceroute (Ring 3) to 127.0.0.1")
                            visible("1  Reached 127.0.0.1")
                            command("/bin/traceroute.elf")
                            visible("Legacy traceroute retired")
                            for name in ("ls.elf", "/bin/dir.elf", "/bin/clear", "cls.elf",
                                         "/BIN/hello.elf", "neofetch.elf"):
                                command(name)
                                visible("Ring 0 programs are disabled for retired aliases")
                            command("ls /bin")
                            visible("ls.uelf")
                            command("DIR -h")
                            visible("Usage: ls")
                            vm.terminate()
                            vm.wait(timeout=5)
                            print("LEGACY text: PASS (one Ring 3 traceroute, old ELF not executed)")
                            return
                        elif trace:
                            if trace_invalid:
                                for spelling in ("traceroute", "/bin/traceroute.uelf"):
                                    command(spelling + " route.test")
                                    wait(lambda: "install matching /bin/traceroute.uelf" in screen().rsplit(spelling + " route.test", 1)[-1],
                                         "invalid installed image rejected")
                                assert not observed_hops and not dns_queries, (observed_hops, dns_queries)
                                command("echo shell-ready")
                                visible("\nshell-ready\n")
                                q("quit")
                                vm.wait(timeout=8)
                                print(f"Traceroute {trace_invalid} ({cpus} vCPU): PASS (no DNS or probes)")
                                return
                            command("runuser trace-ungranted")
                            visible("Trace capability denial PASS")
                            command("/home/users/0/traceroute.uelf -m 1 127.0.0.1")
                            visible("missing or unmarked KCC build")
                            assert not observed_hops, observed_hops
                            command("traceroute -m 1 127.0.0.1")
                            visible("1  Reached 127.0.0.1")
                            command("traceroute -m 31 127.0.0.1")
                            visible("Usage: traceroute")
                            command("traceroute 224.0.0.1")
                            visible("traceroute: invalid unicast destination")
                            command("traceroute -m 2 192.0.2.9")
                            if adapter:
                                visible("1  Hop 10.0.2.2")
                                visible("2  Reached 192.0.2.9")
                                assert observed_hops == [1, 2], observed_hops
                                command("traceroute -m 1 192.0.2.9")
                                visible("traceroute: destination not reached")
                                assert observed_hops == [1, 2, 1], observed_hops
                                command("traceroute -m 2 route.test")
                                wait(lambda: "2  Reached 192.0.2.9" in screen().rsplit("route.test", 1)[-1],
                                     "DNS A answers are traced")
                                assert observed_hops == [1, 2, 1, 1, 2], observed_hops
                                command("/bin/traceroute.uelf -m 2 route.test")
                                wait(lambda: "2  Reached 192.0.2.9" in screen().rsplit("route.test", 1)[-1],
                                     "absolute path traces same two hops")
                                assert observed_hops == [1, 2, 1, 1, 2, 1, 2], observed_hops
                                command("traceroute missing.test")
                                visible("traceroute: could not resolve hostname (DNS A)")
                                assert b"\x07missing\x04test\x00\x00\x01\x00\x01" in dns_queries, dns_queries
                                assert observed_hops == [1, 2, 1, 1, 2, 1, 2], observed_hops
                                # The short trace can display its timeout before
                                # the program exits. Wait for the fresh prompt,
                                # then match the exact long command and its own
                                # header before sending q. Old scrollback has
                                # the same destination and must not trigger it.
                                def trace_prompt_ready():
                                    rows = screen().rstrip().splitlines()
                                    return bool(rows) and rows[-1] == "root@kos:/#"

                                def trace_wait(predicate, description):
                                    try:
                                        wait(predicate, description)
                                    except RuntimeError:
                                        print(screen(), file=sys.stderr)
                                        raise

                                trace_wait(trace_prompt_ready, "prompt after DNS failure")
                                short_trace = "traceroute -m 1 192.0.2.10"
                                command(short_trace)
                                trace_wait(lambda: trace_after_command(screen(), short_trace, "* (timeout)", True),
                                           "short trace timed out and returned to prompt")
                                long_trace = "traceroute -m 30 192.0.2.10"
                                command(long_trace)
                                trace_wait(lambda: trace_after_command(screen(), long_trace,
                                                                       "traceroute (Ring 3) to 192.0.2.10"),
                                           "fresh long trace running")
                                key("q")
                                trace_wait(lambda: trace_after_command(screen(), long_trace, "traceroute: stopped", True),
                                           "long trace stopped and returned to prompt")
                                command("echo shell-ready")
                                visible("\nshell-ready\n")
                                command("traceroute a..test")
                                visible("traceroute: invalid hostname or IPv4 address")
                            else:
                                visible("traceroute: network unavailable")
                            command("traceroute.elf")
                            visible("Legacy traceroute retired")
                            command("tracerouter")
                            wait(lambda: "tracerouter: command not found" in screen(),
                                 "tracerouter is not an alias")
                        if ping:
                            command("ping -c 1 127.0.0.1")
                            visible("Reply from 127.0.0.1")
                            visible("1 probes, 1 replies")
                            command("ping -c 0 127.0.0.1")
                            visible("Usage: ping [-c 1..4] HOST")
                            command("ping 224.0.0.1")
                            visible("ping: invalid unicast destination")
                            command("ping -c 2 10.0.2.2")
                            if adapter:
                                visible("Reply from 10.0.2.2")
                                visible("2 probes, 2 replies")
                                command("ping -c 1 10.0.2.250")
                                visible("1 probes, 0 replies")
                                failure_text = screen().rsplit("ping -c 1 10.0.2.250", 1)[-1]
                                assert "Destination unreachable" in failure_text or "Request timed out" in failure_text
                                assert not dns_queries, "literal IPv4 and bad counts must not query DNS"
                                command("ping -c 1 route.test")
                                visible("Reply from 192.0.2.9")
                                visible("1 probes, 1 replies")
                                assert observed_hops[-1] == socket.inet_aton("192.0.2.9")
                                assert len(dns_queries) == 1 and dns_queries[0].startswith(b"\x05route\x04test\x00")
                                sent = len(observed_hops)
                                command("ping missing.test")
                                visible("ping: could not resolve hostname (DNS A)")
                                assert len(dns_queries) >= 2 and dns_queries[-1].startswith(b"\x07missing\x04test\x00")
                                command("ping a..test")
                                visible("ping: invalid hostname or IPv4 address")
                                assert len(observed_hops) == sent, "failed DNS must not send ICMP"
                            else:
                                visible("ping: network unavailable")
                                command("ping route.test")
                                visible("ping: could not resolve hostname (DNS A)")
                            command("ping.elf")
                            wait(lambda: "Ring 0 programs are disabled" in screen().rsplit("ping.elf", 1)[-1],
                                 "protected mode refuses legacy ping ELF")
                        if hardware:
                            command("lscpu")
                            visible(f"\nCPUs online: {cpus}\n")
                            visible("CPU vendor: ")
                            visible("CPU family: ")
                            command("lshw")
                            visible("PCI boot inventory:")
                            visible("8086:100e class 02/00 network")
                            view = screen()
                            assert "Physical memory: " in view
                            assert re.search(r"PCI boot inventory: [1-9]\d*", view)
                            assert all(s not in view for s in ("BAR=", "MMIO=", "IRQ="))
                            command("hardware_info_app")
                            wait(lambda: "8086:100e class 02/00 network" in screen().rsplit("hardware_info_app", 1)[-1],
                                 "hardware report from the isolated applet")
                            expected = screen().rsplit("hardware_info_app", 1)[-1]
                            assert "Physical memory: " in expected and "PCI boot inventory:" in expected
                            assert all(s not in expected for s in ("BAR=", "MMIO=", "IRQ="))
                            command("hardware_info_app --help")
                            visible("Usage: hardware_info_app")
                            command("hardware_info_app.elf")
                            wait(lambda: "Ring 0 programs are disabled" in screen().rsplit("hardware_info_app.elf", 1)[-1],
                                 "protected mode refuses legacy hardware executable")
                            command("lscpu.elf")
                            visible("Ring 0 programs are disabled")
                        if user_dns and dns_seed_mode == "denied":
                            command("runuser probe-dns-no-seed")
                            visible("DNS no seed denied PASS", 10)
                            visible("runuser: exit 0")
                            assert not dns_queries, "DNS packet emitted without authorized seed"
                            print(f"DNS seed required: PASS ({cpus} vCPU, zero DNS packets)", flush=True)
                        elif user_dns:
                            command("runuser probe-dns")
                            try:
                                visible("dns deadline and reuse PASS", 15)
                                visible("dns nonblocking PASS", 10)
                            except RuntimeError:
                                print("DNS writes:", [q.hex() for q in dns_queries], file=sys.stderr)
                                raise
                            visible("runuser: exit 0")
                            for attempt in range(6):
                                command("clear")
                                wait(lambda: "runuser: exit " not in screen() and "root@kos:" in screen(),
                                     "clear completed DNS probe")
                                command("runuser probe-dns-cleanup")
                                try:
                                    visible("dns cleanup PASS", 15)
                                    visible("runuser: exit 0")
                                except RuntimeError:
                                    print(f"DNS cleanup attempt {attempt + 1}:\n{screen()}", file=sys.stderr)
                                    raise
                            for name in (b"slow", b"route", b"alias", b"target", b"blocked",
                                         b"missing", b"truncated"):
                                assert any(q.startswith(bytes([len(name)]) + name + b"\x04test\x00")
                                           for q in dns_queries), dns_queries
                            names = [q.split(b"\0", 1)[0] for q in dns_queries]
                            assert names.index(b"\x05alias\x04test") < names.index(b"\x06target\x04test"), names
                            assert b"\x07outside\x07invalid" not in names, names
                            print(f"Ring 3 DNS fixture PASS ({cpus} vCPU, alias follow-up and scope denial)",
                                  flush=True)
                            command("clear")
                            wait(lambda: "runuser: exit " not in screen() and "root@kos:" in screen(),
                                 "clear before DNS pair")
                            pair_begin = len(dns_queries)
                            command("runuser probe-dns-pair")

                            def pair_done():
                                visible_text = screen()
                                if "Ring 3 DNS pair FAIL" in visible_text:
                                    raise RuntimeError(visible_text)
                                return all(marker in visible_text for marker in (
                                    "DNS pair cancellation PASS", "DNS pair resolution PASS", "Ring 3 DNS pair PASS"))

                            try:
                                wait(pair_done, "independent DNS resolution and cancellation", 12)
                                if not dns_pair_gate(None):
                                    raise RuntimeError("DNS pair succeeded without concurrent resolver requests")
                            except RuntimeError:
                                print("DNS pair queries:", [q.hex() for q in dns_queries[pair_begin:]], file=sys.stderr)
                                raise
                            finally:
                                pair_begin = None
                            print(f"DNS process pair: PASS ({cpus} vCPU, independent results and cancellation)",
                                  flush=True)
                        command("runuser tcp-abi-disabled")
                        visible("TCP connect disabled PASS")
                        visible("runuser: exit 0")
                        if not user_dns:
                            command("runuser dns-abi-disabled")
                            visible("DNS take disabled PASS")
                        command("runuser 'uno dos'")
                        visible("runuser: exit 42")
                        for expected in ("Hello from KOs Ring 3 (CPL3)", "argv: runuser", "argv: uno dos"):
                            visible(expected)
                        command("cd home")
                        visible("root@kos:/home")
                        command("runuser segundo")
                        visible("argv: segundo")
                        visible("cwd: /home")
                        wait(lambda: screen().count("runuser: exit 42") >= 2, "second exit status", 25)
                        if fresh_home:
                            command("mkdir -p 'users/0/fresh home/child folder'")
                            command("tree 'users/0/fresh home'")
                            visible("|-- child folder/")
                            visible("1 directories, 0 files")
                        if io:
                            def output_after(text, expected, status):
                                command(text)
                                def has_output():
                                    reply = screen().rsplit(text, 1)
                                    return (len(reply) == 2 and expected in reply[1]
                                            and f"runuser: exit {status}" in reply[1])
                                try:
                                    wait(has_output, f"{text}: {expected}", 15)
                                except RuntimeError:
                                    print(screen(), file=sys.stderr)
                                    raise

                            def fresh_output(text, expected):
                                command(text)
                                def has_output():
                                    reply = screen().rsplit(text, 1)
                                    return len(reply) == 2 and expected.casefold() in reply[1].casefold()
                                try:
                                    wait(has_output, f"{text}: {expected}", 25)
                                except RuntimeError:
                                    print(screen(), file=sys.stderr)
                                    raise

                            fresh_output("ls -l", "examples/")
                            fresh_output("ls -l /", "etc/")
                            fresh_output("ls /etc", "root-list.txt")
                            fresh_output("DIR /etc", "root-list.txt")
                            fresh_output("/bin/ls.uelf /etc", "root-list.txt")
                            for name in ("ls -z", "dir -z", "/bin/ls.uelf -z"):
                                fresh_output(name, "Usage: ls")
                            for name in ("ls.elf", "/bin/dir.elf", "cls.elf", "/bin/neofetch.elf"):
                                fresh_output(name, "Ring 0 programs are disabled for retired aliases")
                            fresh_output("dir users/21", "private.txt")
                            fresh_output("cat users/21/private.txt", "ring3fixture")

                            output_after("runuser ls examples", "Nice Name.txt", 0)
                            output_after("runuser cat 'examples/nice name.txt'", "ring3fixture", 0)
                            command("cat 'examples/direct name.txt'")
                            visible("\ndirect output\n")
                            command("ls examples/listing")
                            visible("Last entry checkpoint.txt")
                            for _ in range(4):
                                if "Entry 00 with a long name.txt" in screen():
                                    break
                                key("pgup")
                            visible("Entry 00 with a long name.txt")
                            command("dir examples")
                            visible("Direct Name.txt")
                            assert "Hidden Leaf.txt" not in screen()
                            command("ls -la examples")
                            visible("file 15 Hidden Leaf.txt")
                            command("mkdir 'users/0/absent parent/sub'")
                            visible("mkdir: not found: users/0/absent parent/sub")
                            command("mkdir -p 'users/0/my tree/deep leaf'")
                            command("mkdir -p 'users/0/my tree/deep leaf'")
                            command("mkdir 'users/0/my tree'")
                            visible("mkdir: already exists: users/0/my tree")
                            command("mkdir -p users/21/not-allowed")
                            visible("mkdir: access denied: users/21/not-allowed")
                            command("mkdir -p examples/not-allowed")
                            visible("mkdir: access denied: examples/not-allowed")
                            command("mkdir -p users/0/../21/escaped")
                            visible("mkdir: access denied: users/0/../21/escaped")
                            command("tree 'users/0/my tree'")
                            visible("|-- deep leaf/")
                            visible("1 directories, 0 files")
                            command("tree -d 1 'users/0/my tree'")
                            visible("[tree: depth or entry limit reached]")
                            fresh_output("tree users/21", "|-- private.txt")
                            command("cd '~/my tree'")
                            visible("root@kos:~/my tree#")
                            command("pwd")
                            visible("\n/home/users/0/my tree\n")
                            command("cd ~")
                            visible("root@kos:~#")
                            output_after("runuser append notes.txt alpha", "", 0)
                            output_after("runuser append notes.txt beta", "", 0)
                            output_after("runuser cat notes.txt", "alphabeta", 0)
                            output_after("runuser append readonly.txt blocked", "access denied", 1)
                            output_after("runuser cat ../21/private.txt", "access denied", 1)
                            output_after("runuser ls /etc", "access denied", 1)
                            command("runuser read")
                            visible("runuser: type one key")
                            key("z")
                            visible("key: z")
                        if mutate:
                            if not io:
                                command("cd users/0")
                            prompt = "root@kos:~#"

                            def at_prompt():
                                rows = screen().rstrip().splitlines()
                                return bool(rows) and rows[-1] == prompt

                            # Successful file applets (mv/rm) are deliberately
                            # silent. Their next prompt is the completion
                            # boundary, not the delay after sending Enter.
                            # The previous prompt is also visible in history;
                            # require the current final row and the exact echo.
                            wait(at_prompt, "private shell ready for mutations", 25)

                            def mutation_command(text):
                                command(text)
                                def returned():
                                    rows = screen().rstrip().splitlines()
                                    return (bool(rows) and rows[-1] == prompt and
                                            any(row.startswith(prompt) and
                                                row.endswith(text) for row in rows[:-1]))
                                try:
                                    wait(returned, f"fresh prompt after {text}", 25)
                                except RuntimeError:
                                    print(screen(), file=sys.stderr)
                                    raise

                            mutation_command("mv 'from leaf.txt' 'keep leaf.txt'")
                            visible("mv: already exists:")
                            mutation_command("mv 'from leaf.txt' ../21/stolen.txt")
                            visible("mv: access denied:")
                            mutation_command("mv '../21/other user.txt' incoming.txt")
                            visible("mv: access denied: ../21/other user.txt")
                            mutation_command("mv protected.txt altered.txt")
                            visible("mv: access denied: protected.txt")
                            mutation_command("mv 'from leaf.txt' 'target/moved leaf.txt'")
                            mutation_command("cat 'target/moved leaf.txt'")
                            visible("\nmove fixture\n")
                            mutation_command("mv 'folder before' 'folder after'")
                            mutation_command("mv 'folder after' 'target/must not move'")
                            visible("mv: I/O failed: folder after")
                            mutation_command("tree 'folder after'")
                            visible("1 files")
                            mutation_command("rm -r 'folder after'")
                            visible("no recursive deletion")
                            mutation_command("rm 'empty folder'")
                            visible("rm: is a directory: empty folder")
                            mutation_command("rm ../21/other.txt")
                            visible("rm: access denied: ../21/other.txt")
                            mutation_command("rm /home/examples/hola.c")
                            visible("rm: access denied: /home/examples/hola.c")
                            mutation_command("rm protected.txt")
                            visible("rm: access denied: protected.txt")
                            mutation_command("rm 'drop leaf.txt/.'")
                            visible("rm: invalid path or request:")
                            mutation_command("cat 'drop leaf.txt'")
                            visible("\ndelete fixture\n")
                            mutation_command("rm -- 'drop leaf.txt' 'drop second.txt'")
                            mutation_command("cat 'drop leaf.txt'")
                            visible("cat: not found: drop leaf.txt")
                        if sshd_catalog:
                            snapshots = []
                            states = work / "sockets.bin"
                            for name, addr, length in sshd_catalog:
                                q("pmemsave", val=addr, size=length, filename=str(states))
                                data = states.read_bytes()
                                assert len(data) == length
                                snapshots.append(data)
                            for line, expected in (
                                ("ss", "ss: TCP/UDP socket listing unavailable in Ring 3."),
                                ("sshd", "sshd: SSH server not implemented in KOs; no port opened."),
                                ("sshd 2222", "sshd: SSH server not implemented in KOs; no port opened."),
                                ("/bin/sshd.elf", "Ring 0 programs are disabled"),
                                ("ss", "ss: TCP/UDP socket listing unavailable in Ring 3."),
                            ):
                                time.sleep(0.35)
                                command(line)
                                def has_output():
                                    rows = screen().splitlines()
                                    echoes = [i for i, row in enumerate(rows) if row.endswith(" " + line)]
                                    return bool(echoes) and any(expected in row for row in rows[echoes[-1]+1:])
                                wait(has_output, f"{line}: {expected}")
                            assert "listening on tcp" not in screen()
                            for (name, addr, length), baseline in zip(sshd_catalog, snapshots):
                                q("pmemsave", val=addr, size=length, filename=str(states))
                                assert states.read_bytes() == baseline, f"{name} changed after sshd"
                            print(f"Protected sshd catalog ({cpus} vCPU): PASS (no ELF, diagnostic and unchanged socket table)")
                            q("quit")
                            vm.wait(timeout=8)
                            return
                        if net:
                            command("runuser ifconfig")
                            visible("runuser: exit 0")
                            if adapter:
                                for expected in ("MAC: 52:54:00:12:34:56", "IPv4: 10.0.2.77",
                                                 "Mask: 255.255.255.0", "Gateway: 10.0.2.2", "DNS: 10.0.2.3"):
                                    visible(expected)
                            else:
                                visible("no Ethernet adapter")
                            command("runuser ifconfig up")
                            visible("Ring 3 supports read-only diagnostics")
                            visible("runuser: exit 1")
                            command("mac --help")
                            visible("Usage: mac [status|random|restore]")
                            command("mac")
                            if adapter:
                                visible("Ethernet MAC (Ring 3)")
                                visible("Active:   52:54:00:12:34:56")
                                visible("Original: 52:54:00:12:34:56")
                            else:
                                visible("mac: no supported Ethernet adapter (Ring 3).")
                            command("mac status")
                            wait(lambda: ("Original: 52:54:00:12:34:56" if adapter else
                                          "mac: no supported Ethernet adapter (Ring 3).")
                                 in screen().rsplit("mac status", 1)[-1],
                                 "mac status before repeating any previous output")
                            command("mac invalid")
                            visible("mac: Ring 3 supports only status")
                            command("mac.elf")
                            wait(lambda: "Ring 0 programs are disabled" in
                                 screen().rsplit("mac.elf", 1)[-1],
                                 "protected mode refuses legacy mac ELF")
                            command("ss --help")
                            visible("Usage: ss [-tulnp]")
                            command("ss")
                            visible("ss: TCP/UDP socket listing unavailable in Ring 3.")
                            command("ss -tulnp")
                            wait(lambda: "ss: TCP/UDP socket listing unavailable in Ring 3." in
                                 screen().rsplit("ss -tulnp", 1)[-1],
                                 "accept combined ss options")
                            command("ss -z")
                            wait(lambda: "Ring 3 program finished with code 2" in
                                 screen().rsplit("ss -z", 1)[-1],
                                 "reject unsupported ss option")
                            command("ss.elf")
                            wait(lambda: "Ring 0 programs are disabled" in
                                 screen().rsplit("ss.elf", 1)[-1],
                                 "protected mode refuses legacy ss ELF")
                            if adapter:
                                create_account(command, screen, 'macreader', 'labpass')
                                visible("User added")
                                switch_account(command,screen,"macreader","labpass")
                                visible("macreader@kos:")
                                command("mac status")
                                wait(lambda: "Ethernet MAC (Ring 3)" in
                                     screen().rsplit("mac status", 1)[-1],
                                     "regular users can use the bundled MAC reader")
                                for op in ("random", "restore"):
                                    line = "mac " + op
                                    command(line)
                                    wait(lambda: "changing the address requires root" in
                                         screen().rsplit(line, 1)[-1],
                                         "MAC mutation still requires root: " + op)
                                switch_account(command,screen,"root","root")
                        if isolated_elf:
                            boot = serial.read_text(errors="replace")
                            assert "Execution mode: PROTECTED" in boot
                            assert "initd: external startup scripts disabled" in boot
                            assert "spawned init (thread)" not in boot
                            command("/home/users/0/bad.uelf")
                            visible("missing or unmarked KCC build")
                            command("/home/users/0/demo.uelf direct")
                            visible("argv: direct")
                            visible("Ring 3 program finished with code 42")
                        command("echo -n -- 'isolated echo'")
                        visible("\nisolated echoroot@kos:")
                        command("pwd")
                        visible("\n/home/users/0\n" if io or mutate else "\n/home\n")
                        if isolated_elf:
                            command("ifconfig")
                            visible("eth0 (Ring 3)")
                            command("ifconfig up")
                            visible("Ring 3 supports read-only diagnostics")
                            visible("Ring 3 program finished with code 1")
                        command("echo.elf mustnotrun")
                        visible("Ring 0 programs are disabled")
                        command("runuser survived")
                        visible("argv: survived")
                        visible("root@kos:")
                        if io:
                            create_account(command, screen, 'readonly', 'labpass')
                            switch_account(command,screen,"readonly","labpass")
                            visible("readonly@kos:")
                            fresh_output("ls /etc", "ls: access denied: /etc")
                            fresh_output("dir /etc", "ls: access denied: /etc")
                            fresh_output("/bin/ls.uelf /etc", "ls: access denied: /etc")
                            fresh_output("dir /home/users/0", "ls: access denied: /home/users/0")
                            fresh_output("cat /home/users/21/private.txt",
                                         "cat: access denied: /home/users/21/private.txt")
                            fresh_output("ls /home/examples", "Nice Name.txt")
            except Exception:
                if adapter and serial.exists():
                    print("--- QEMU network test: serial boot log ---", file=sys.stderr)
                    print(serial.read_text(errors="replace")[-24000:], file=sys.stderr)
                raise
            finally:
                if vm.poll() is None:
                    vm.terminate()
                    try:
                        vm.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        vm.kill()
                        vm.wait()

        if examples:
            for name in ("hola", "primos", "adivina", "agenda", "kcursers_demo"):
                elf = subprocess.check_output(["mtype", "-i", str(disk),
                                               f"::/home/users/0/console/{name}.uelf"])
                assert elf[:4] == b"\x7fELF" and struct.unpack_from("<I", elf, 36)[0] == 0x4B4F5301, name
            assert subprocess.check_output(["mtype", "-i", str(disk),
                                            "::/home/users/0/console/agenda.txt"]) == (
                b"Ana 611222333\nLuis 622333444\nMarta 600111222\n")
            assert subprocess.run(["mdir", "-i", str(disk), "::/home/examples/agenda.txt"],
                                  capture_output=True).returncode != 0
        if fresh_home:
            subprocess.run(["mdir", "-i", str(disk), "::/home/users/0/fresh home/child folder/"],
                           check=True, stdout=subprocess.DEVNULL)
            subprocess.run(["fsck.fat", "-n", str(disk)], check=True)
        if io:
            for path, data in (("::/home/users/0/notes.txt", b"alphabeta"),
                               ("::/home/users/0/readonly.txt", b"ring3fixture\n"),
                               ("::/home/users/21/private.txt", b"ring3fixture\n")):
                assert subprocess.check_output(["mtype", "-i", str(disk), path]) == data, path
            assert subprocess.run(["mdir", "-i", str(disk), "::/home/users/0/my tree/deep leaf/"],
                                  capture_output=True).returncode == 0
            for forbidden in ("::/home/users/0/absent parent", "::/home/users/21/not-allowed",
                              "::/home/users/21/escaped", "::/home/examples/not-allowed"):
                assert subprocess.run(["mdir", "-i", str(disk), forbidden],
                                      capture_output=True).returncode != 0, forbidden
            subprocess.run(["fsck.fat", "-n", str(disk)], check=True)
        if mutate:
            for rel, data in {
                "0/target/moved leaf.txt": b"move fixture\n",
                "0/Keep Leaf.txt": b"do not replace\n",
                "0/Protected.txt": b"protected fixture\n",
                "0/folder after/child.txt": b"inside the renamed directory\n",
                "21/Other User.txt": b"other user's fixture\n",
            }.items():
                assert subprocess.check_output(["mtype", "-i", str(disk), f"::/home/users/{rel}"]) == data, rel
            for rel in ("0/From Leaf.txt", "0/Drop Leaf.txt", "0/Drop Second.txt",
                        "0/altered.txt", "0/incoming.txt", "0/folder before",
                        "0/target/must not move", "21/stolen.txt"):
                result = subprocess.run(["mdir", "-i", str(disk), f"::/home/users/{rel}"],
                                        capture_output=True)
                assert result.returncode != 0, rel
            for path in ("::/home/users/0/empty folder", "::/home/examples/hola.c"):
                subprocess.run(["mdir", "-i", str(disk), path], check=True, stdout=subprocess.DEVNULL)
            if not io:
                subprocess.run(["fsck.fat", "-n", str(disk)], check=True)
        print(f"runuser: PASS ({cpus} vCPU, shell, argv/exit, protected launch policy"
              + (", FAT32 I/O and terminal input" if io else "")
              + (", private rename and unlink" if mutate else "")
              + (", read-only RTC and memory" if system else "")
              + (", serial/parallel isolated prime counts" if smpbench else "")
              + (", x87 state across scheduled sleeps" if fpu else "")
              + (", private page-crossing memory checks" if memory else "")
              + (", five console examples in Ring 3" if examples else "")
              + (", monitor snapshots and keyboard exit" if monitor else "")
              + (", scoped ICMP trace with " + ("two-hop fixture" if adapter else "no NIC") if trace else "")
              + (", scoped ICMP echo with " + ("e1000" if adapter else "no NIC") if ping else "")
              + (", CPU and cached PCI inventory" if hardware else "")
              + (", read-only network with " + ("e1000" if adapter else "no NIC") if net else "")
              + ")")


if __name__ == "__main__":
    if len(sys.argv) not in (3, 4, 5) or (len(sys.argv) == 4 and sys.argv[3] not in ("--io", "--net", "--fresh-home", "--mutate", "--system", "--monitor", "--memtest", "--fputest", "--smpbench", "--hardware", "--ping", "--traceroute", "--examples", "--clear-shell", "--user-dns")) or (
            len(sys.argv) == 5 and sys.argv[3] not in ("--policy", "--sshd-catalog")):
        raise SystemExit("usage: ring3_runuser_test.py <iso> <seed> [--io|--net|--fresh-home|--mutate|--system|--monitor|--memtest|--fputest|--smpbench|--hardware|--ping|--traceroute|--examples|--clear-shell|--user-dns|--policy <elf>|--sshd-catalog <kernel-elf>]")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    mode = sys.argv[3] if len(sys.argv) > 3 else ""
    elf = Path(sys.argv[4]).resolve(strict=True) if mode == "--policy" else None
    sshd_catalog = None
    if mode == "--sshd-catalog":
        symbols = subprocess.check_output(["nm", "-S", str(Path(sys.argv[4]).resolve(strict=True))], text=True)
        allowed = {"_ZL12socket_table", "_ZL12socket_count"}
        sshd_catalog = [(name, int(addr, 16), int(size, 16))
                        for addr, size, _, name in (line.split() for line in symbols.splitlines() if len(line.split()) == 4)
                        if name in allowed]
        assert {name for name, _, _ in sshd_catalog} == allowed, "kernel socket symbols missing"
    cpus = [int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1, 4]
    for cpu in cpus:
        run(iso, seed, cpu, io=mode == "--io", net=mode == "--net", adapter=mode in ("--net", "--hardware", "--ping", "--traceroute", "--sshd-catalog", "--user-dns"), isolated_elf=elf,
            fresh_home=mode == "--fresh-home", mutate=mode in ("--io", "--mutate"),
            system=mode in ("--system", "--policy"), monitor=mode == "--monitor", memory=mode == "--memtest", fpu=mode == "--fputest", smpbench=mode == "--smpbench",
            hardware=mode == "--hardware", ping=mode == "--ping", trace=mode == "--traceroute", examples=mode == "--examples", sshd_catalog=sshd_catalog, clear_shell=mode == "--clear-shell", user_dns=mode == "--user-dns")
    if mode == "--net" and 1 in cpus:
        run(iso, seed, 1, net=True, adapter=False)
    if mode == "--ping" and 1 in cpus:
        run(iso, seed, 1, ping=True, adapter=False)
    if mode == "--traceroute":
        for cpu in cpus:
            for invalid in ("missing", "foreign"):
                run(iso, seed, cpu, trace=True, adapter=True, trace_invalid=invalid)
    if mode == "--traceroute" and 1 in cpus:
        run(iso, seed, 1, trace=True, adapter=False)
        run(iso, seed, 1, trace=True, legacy_trace=True)
