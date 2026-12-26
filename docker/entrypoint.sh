#!/bin/sh
# Boot KOs in QEMU inside the container.
#
#   KOS_VGA    auto (default: virtio when there is 3D, else vmware) | virtio (the
#              virtio-gpu is the display and KOs draws the desktop with it: 3D
#              windows are shown without a copy) | vmware (VMware SVGA) | std
#   KOS_GPU    off (default) | d3d12 | dri | soft: a virtio-gpu with VirGL,
#              the display or next to it (KOS_VGA). d3d12: drawn by the Windows GPU through WSL (needs
#              /dev/dxg, /usr/lib/wsl and a /dev/dri render node); dri: by a Mesa
#              driver on /dev/dri; soft: by the CPU (llvmpipe, also needs /dev/dri).
#              `make docker-run` passes what each one needs
#   KOS_GPU_OPTIONAL  1: if that 3D does not work, go on without it
#   KOS_MEM    guest RAM in MB (default 512)
#   KOS_CPUS   processors for the guest (default 4, 1-16; KOs uses all of them)
#   KOS_ACCEL  tcg (default, what the project's qemu targets use) | kvm | auto
#              (KVM currently hangs in the e1000 driver during boot)
#   KOS_NET    user (default: QEMU user-mode NAT; ping works, traceroute
#              only shows one hop) | tap (routed NAT through a tap device in
#              the container: TTLs drop at each real router, so traceroute
#              shows every hop; needs --cap-add NET_ADMIN --device /dev/net/tun
#              --sysctl net.ipv4.ip_forward=1, which `make docker-run NET=tap` adds)
#   KOS_AUDIO  none (default: Intel HDA, output discarded, so programs have a
#              sound card) | wav (Intel HDA, output written to /out/kos-audio.wav;
#              mount /out, `make docker-run AUDIO=wav` does) | off (no sound
#              card) | pa (Intel HDA played through the host's PulseAudio:
#              mount its socket at /run/kos-pulse/native, `make docker-run`
#              does when it finds one). noVNC carries no sound itself.
#   KOS_AUDIO_TEST  <hz>:<ms>[:<stall_ms>]: KOs plays that tone once at boot
#              (QEMU fw_cfg opt/kos/audiotest) and logs "audiotest: ..." lines
#
# The data disk lives in /data/disk.img. If /data is a volume the disk
# persists between runs; otherwise each container starts from a clean copy.
set -e

if [ -L /data/disk.img ] || { [ -e /data/disk.img ] && [ ! -f /data/disk.img ]; }; then
    echo "[kos] refusing non-regular /data/disk.img" >&2
    exit 1
fi
if [ ! -f /data/disk.img ]; then
    echo "[kos] initializing a new disk from the template"
    stage=$(mktemp /data/.kos-seed.XXXXXX)
    trap 'rm -f -- "$stage"' EXIT
    cp /opt/kos/disk.img "$stage"
    # Winning a concurrent copy must not overwrite the other working disk.
    if ! ln -T -- "$stage" /data/disk.img; then
        [ -f /data/disk.img ] && [ ! -L /data/disk.img ] || exit 1
    fi
    rm -f -- "$stage"
    trap - EXIT
fi

accel="${KOS_ACCEL:-tcg}"
if [ "$accel" = "auto" ]; then
    if [ -w /dev/kvm ]; then accel=kvm; else accel=tcg; fi
fi

# Guest network. The guest's defaults (MODE=dhcp in /etc/network.cfg) are
# 10.0.2.15/24, gateway 10.0.2.2, DNS 10.0.2.3 in both modes.
net="${KOS_NET:-user}"
if [ "$net" = "tap" ]; then
    ns=$(awk '/^nameserver/ { print $2; exit }' /etc/resolv.conf)
    ip tuntap add dev tap0 mode tap
    ip addr add 10.0.2.2/24 dev tap0
    ip addr add 10.0.2.3/24 dev tap0
    ip link set tap0 up
    # DNS sent to 10.0.2.3 goes to the container's resolver.
    iptables -t nat -A PREROUTING -i tap0 -d 10.0.2.3 -p udp --dport 53 -j DNAT --to-destination "$ns"
    iptables -t nat -A PREROUTING -i tap0 -d 10.0.2.3 -p tcp --dport 53 -j DNAT --to-destination "$ns"
    iptables -t nat -A POSTROUTING -s 10.0.2.0/24 ! -o tap0 -j MASQUERADE
    set -- -netdev tap,id=net0,ifname=tap0,script=no,downscript=no "$@"
    echo "[kos] NET=tap (routed NAT, DNS via $ns)"
else
    set -- -netdev user,id=net0 "$@"
    echo "[kos] NET=user (QEMU user-mode NAT)"
fi

# Audio (opt-in). The WAV header is completed when QEMU exits (docker stop).
case "${KOS_AUDIO:-none}" in
    off) ;;
    pa)
        # The host's PulseAudio socket, mounted by `make docker-run AUDIO=pa`
        if [ ! -S /run/kos-pulse/native ]; then
            echo "[kos] AUDIO=pa needs the host's PulseAudio socket at /run/kos-pulse/native" >&2
            exit 2
        fi
        set -- -audiodev pa,id=snd0,server=unix:/run/kos-pulse/native,out.frequency=48000 -device intel-hda -device hda-duplex,audiodev=snd0 "$@"
        echo "[kos] AUDIO=pa (Intel HDA played through the host's PulseAudio)" ;;
    wav)
        mkdir -p /out
        set -- -audiodev wav,id=snd0,path=/out/kos-audio.wav -device intel-hda -device hda-duplex,audiodev=snd0 "$@"
        echo "[kos] AUDIO=wav -> /out/kos-audio.wav" ;;
    none)
        set -- -audiodev none,id=snd0 -device intel-hda -device hda-duplex,audiodev=snd0 "$@"
        echo "[kos] AUDIO=none (Intel HDA, output discarded)" ;;
    *)
        echo "[kos] unknown KOS_AUDIO=${KOS_AUDIO} (off, none, pa or wav)" >&2
        exit 2 ;;
esac
# The clocks' time zone: the host's, which `make docker-run` passes as KOS_TZ
# (kernel/docs/date_time.md). Without it KOs uses the public address's country.
if [ -n "${KOS_TZ:-}" ]; then
    case "$KOS_TZ" in
        *[!A-Za-z0-9/_+-]*) echo "[kos] ignoring KOS_TZ=$KOS_TZ (not a zone name)" >&2 ;;
        *) set -- -fw_cfg "name=opt/kos/timezone,string=${KOS_TZ}" "$@"
           echo "[kos] time zone: ${KOS_TZ}" ;;
    esac
fi
if [ -n "${KOS_AUDIO_TEST:-}" ]; then
    set -- -fw_cfg "name=opt/kos/audiotest,string=${KOS_AUDIO_TEST}" "$@"
    echo "[kos] audio self-test: ${KOS_AUDIO_TEST}"
fi

# The display. With 3D and no other card asked for, the virtio-gpu is also it
vga="${KOS_VGA:-auto}"
case "$vga" in auto|virtio) gpu_device=virtio-vga-gl ;; *) gpu_device=virtio-gpu-gl-pci ;; esac

# 3D. QEMU draws VirGL with EGL on a render node; VNC still shows the screen.
display="-display vnc=0.0.0.0:0"
gpu="${KOS_GPU:-off}"
case "$gpu" in
    off) ;;
    d3d12)
        export GALLIUM_DRIVER=d3d12
        export LD_LIBRARY_PATH="/usr/lib/wsl/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" ;;
    dri) ;;
    soft)
        export LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe ;;
    *)
        echo "[kos] unknown KOS_GPU=$gpu (off, d3d12, dri or soft)" >&2
        exit 2 ;;
esac
if [ "$gpu" != off ]; then
    # Start QEMU once with nothing but the 3D device: it quits at once if it can
    if echo quit | timeout 20 qemu-system-i386 -nodefaults -S -machine pc -display egl-headless \
            -device "$gpu_device" -monitor stdio >/tmp/gpu-check.log 2>&1; then
        display="-display egl-headless -vnc 0.0.0.0:0"
        set -- -device "$gpu_device" "$@"
        [ "$gpu_device" = virtio-vga-gl ] && vga=none
        echo "[kos] GPU=$gpu ($gpu_device with VirGL; the log below names the host renderer)"
    else
        echo "[kos] GPU=$gpu does not work here:" >&2
        sed 's/^/[kos]   /' /tmp/gpu-check.log >&2
        [ "${KOS_GPU_OPTIONAL:-0}" = 1 ] || exit 2
        unset GALLIUM_DRIVER LIBGL_ALWAYS_SOFTWARE
        echo "[kos] starting without 3D" >&2
    fi
fi

[ "$vga" = auto ] && vga=vmware     # no 3D

# noVNC (browser) -> websockify -> QEMU VNC on 5900
websockify --web /usr/share/novnc 6080 localhost:5900 >/tmp/websockify.log 2>&1 &

echo "[kos] VGA=${vga} MEM=${KOS_MEM}MB CPUS=${KOS_CPUS:-4} ACCEL=${accel}"
echo "[kos] Browser: http://localhost:6080/vnc.html?autoconnect=1&resize=scale"
echo "[kos] VNC client: localhost:5900"
echo "[kos] Serial console follows (docker logs)"
# The Docker-specific ISO explicitly trusts its controlled QEMU CPU.
# Physical ISO builds and unsupported RDSEED continue to fail closed.
case "$accel" in
    kvm) cpu=host ;;
    *) cpu=max,rdseed=on,hypervisor=on ;;
esac

# shellcheck disable=SC2086  # $display is several words
exec qemu-system-i386 \
    -boot d -cdrom /opt/kos/mykernel.iso \
    -drive file=/data/disk.img,format=raw,if=ide,index=0 \
    -m "${KOS_MEM:-512}" -smp "${KOS_CPUS:-4}" -accel "$accel" -cpu "$cpu" \
    -vga "$vga" -machine usb=off \
    $display \
    -serial stdio \
    -device e1000,netdev=net0 \
    "$@"
