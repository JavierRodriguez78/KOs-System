#!/usr/bin/env bash
# Build the ISO with -DKOS_VFAT_READ_TEST=ON before running this check.
set -euo pipefail
if [[ $# != 1 || ! -f $1 ]]; then
    echo "Usage: bash tools/vfat_read_test.sh <test ISO>" >&2
    exit 2
fi
iso=$(realpath -- "$1")
tmp=$(mktemp -d)
pid=
cleanup() {
    if [[ -n $pid ]]; then kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; fi
    # Delete only files created by this invocation, in its private directory.
    rm -f -- "$tmp"/{fat32.img,fat16.img,write.img,marker,PLAIN.TXT,payload,serial.log,qemu.log,test}
    rmdir -- "$tmp"
}
trap cleanup EXIT
export LC_ALL=C.UTF-8
unset MTOOLS_NO_VFAT
root=$(cd -- "$(dirname -- "$0")/.." && pwd)
python3 -B "$root/tools/ci_compile.py" g++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-pie -no-pie \
    -I"$root/kernel/include" "$root/tools/tests/vfat_name_test.cpp" -o "$tmp/test"
"$tmp/test"
d32=$tmp/fat32.img
d16=$tmp/fat16.img
truncate -s 128M "$d32"
truncate -s 32M "$d16"
mkfs.fat -F 32 -s 1 "$d32" >/dev/null
mkfs.fat -F 16 "$d16" >/dev/null
printf 'OLD' > "$tmp/PLAIN.TXT"
printf 'LFN PASS' > "$tmp/payload"
folder='::/Documentos de prueba/Copia de trabajo'
mmd -i "$d32" '::/Documentos de prueba' "$folder"
mcopy -i "$d32" "$tmp/PLAIN.TXT" ::/
mcopy -i "$d16" "$tmp/PLAIN.TXT" ::/FAT16.TXT
# Dot/dot-dot + 13 short entries = 15 slots; the LFN group spans two
# physically separate, one-sector clusters.
for i in $(seq -w 1 13); do mcopy -i "$d32" "$tmp/PLAIN.TXT" "$folder/FILL$i.TXT"; done
mcopy -i "$d32" "$tmp/payload" "$folder/Texto de edición.txt"
MTOOLS_NO_VFAT=1 mcopy -i "$d32" "$tmp/PLAIN.TXT" "$folder/EDICI_~1.TXT"

boot() {
    : > "$tmp/serial.log"
    local snapshot=(-snapshot)
    if [[ ${3:-} = write ]]; then snapshot=(); fi
    qemu-system-i386 "${snapshot[@]}" -boot d -m 256 -smp 1 -accel tcg \
        -display none -monitor none -serial file:"$tmp/serial.log" -nic none \
        -cdrom "$iso" -drive "file=$1,format=raw,if=ide,cache=writethrough" > "$tmp/qemu.log" 2>&1 &
    pid=$!
    for _ in $(seq 1 35); do
        if grep -Fq "$2: " "$tmp/serial.log"; then break; fi
        if ! kill -0 "$pid" 2>/dev/null; then break; fi
        sleep 1
    done
    grep -E '^vfat[ -]' "$tmp/serial.log" || tail -50 "$tmp/serial.log"
    grep -Fq "$2: PASS" "$tmp/serial.log"
    if [[ $2 = vfat-read ]]; then grep -Fq "vfat-alias: PASS" "$tmp/serial.log"; fi
    kill "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
    pid=
}
boot "$d32" vfat-read
boot "$d16" vfat-fat16
# The write VM can change this private, disposable image. Verify its
# directory entries and contents from the host only after QEMU stops.
cp --sparse=always "$d32" "$tmp/write.img"
dwrite="$tmp/write.img"
printf W > "$tmp/marker"
mcopy -i "$dwrite" "$tmp/marker" ::/WRITETST.FLG
mmd -i "$dwrite" ::/ROLLBACK
for i in $(seq -w 1 13); do mcopy -i "$dwrite" "$tmp/PLAIN.TXT" "::/ROLLBACK/FILL$i.TXT"; done
boot "$dwrite" vfat-syscall write
grep -Fq "vfat-write: PASS" "$tmp/serial.log"
grep -Fq "vfat-mutation: PASS" "$tmp/serial.log"
where='::/Escritura de prueba/Sección de prueba'
test "$(mtype -i "$dwrite" "$where/Informe de edición.txt")" = VFAT-OK
test "$(mtype -i "$dwrite" "$where/INFORM~1.TXT")" = VFAT-OK
test "$(mtype -i "$dwrite" "$where/Archivo vacío.txt")" = VFAT-OK
test "$(mtype -i "$dwrite" "$where/PIEZA movida.txt")" = VFAT-MV
test "$(mtype -i "$dwrite" "$where/PIEZAM~1.TXT")" = VFAT-MV
test "$(mtype -i "$dwrite" ::/ESPACIO/ORIG.TXT)" = VFAT-MV
test "$(mtype -i "$dwrite" ::/ROLLBACK/FILL13.TXT)" = OLD
if mtype -i "$dwrite" '::/ROLLBACK/Texto que no debe quedar visible.txt' > /dev/null 2>&1 ||
   mtype -i "$dwrite" '::/ROLLBACK/No hay espacio.txt' > /dev/null 2>&1; then
    echo "Unexpected failed file on disk" >&2
    exit 1
fi
mdel -i "$dwrite" ::/WRITETST.FLG
mcopy -i "$dwrite" "$tmp/marker" ::/REMTST.FLG
boot "$dwrite" vfat-remount
fsck.fat -n "$dwrite"
printf '%s\n' 'Host VFAT verification: PASS'
