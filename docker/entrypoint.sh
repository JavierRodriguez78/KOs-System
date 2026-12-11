#!/bin/sh
# Boot KOs in QEMU inside the container.
#
#   KOS_VGA    vmware (GPU backend, default) | std
#   KOS_MEM    guest RAM in MB (default 512)
#   KOS_ACCEL  tcg (default, what the project's qemu targets use) | kvm | auto
#              (KVM currently hangs in the e1000 driver during boot)
#
# The data disk lives in /data/disk.img. If /data is a volume the disk
# persists between runs; otherwise each container starts from a clean copy.
set -e

if [ ! -f /data/disk.img ]; then
    echo "[kos] creating /data/disk.img from the image"
    cp /opt/kos/disk.img /data/disk.img
fi

accel="${KOS_ACCEL:-tcg}"
if [ "$accel" = "auto" ]; then
    if [ -w /dev/kvm ]; then accel=kvm; else accel=tcg; fi
fi

# noVNC (browser) -> websockify -> QEMU VNC on 5900
websockify --web /usr/share/novnc 6080 localhost:5900 >/tmp/websockify.log 2>&1 &

echo "[kos] VGA=${KOS_VGA} MEM=${KOS_MEM}MB ACCEL=${accel}"
echo "[kos] Browser: http://localhost:6080/vnc.html?autoconnect=1&resize=scale"
echo "[kos] VNC client: localhost:5900"
echo "[kos] Serial console follows (docker logs)"

exec qemu-system-i386 \
    -boot d -cdrom /opt/kos/mykernel.iso \
    -drive file=/data/disk.img,format=raw,if=ide,index=0 \
    -m "${KOS_MEM:-512}" -smp 1 -accel "$accel" \
    -vga "${KOS_VGA:-vmware}" -machine usb=off \
    -display vnc=0.0.0.0:0 \
    -serial stdio \
    -netdev user,id=net0 -device e1000,netdev=net0 \
    "$@"
