# KOs-System in Docker
#
# Stage 1 builds the bootable ISO and the FAT32 data disk from source.
# Stage 2 only carries QEMU + noVNC and runs the OS, showing its screen
# over VNC (port 5900) and in the browser through noVNC (port 6080).
#
# Usually driven from the top-level Makefile: `make docker-build docker-run`.

# ---------------------------------------------------------------- build ----
FROM ubuntu:24.04 AS build

ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential gcc-multilib g++-multilib cmake \
        grub-pc-bin grub-common xorriso mtools dosfstools python3 \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

# Out-of-source build; the iso and diskimg targets also compile the /bin apps.
RUN cmake -S /src -B /build -G "Unix Makefiles" -DKOS_TRUSTED_VM_ENTROPY=ON \
    && cmake --build /build --target iso diskimg -j"$(nproc)" \
    && python3 -B tools/bin_audit.py --kernel /build/mykernel.bin --seed /build/images/kos-seed.img \
    && mkdir -p /out \
    && cp /build/mykernel.iso /out/mykernel.iso \
    && cp /build/images/kos-seed.img /out/disk.img

# -------------------------------------------------------------- runtime ----
FROM ubuntu:24.04

ARG DEBIAN_FRONTEND=noninteractive
# QEMU's PulseAudio driver (AUDIO=pa) is a 27 KB module shipped in
# qemu-system-gui, which would also bring GTK and SDL: take only the module
# (same version as qemu-system-x86, from the same package lists) and libpulse0.
# qemu-system-modules-opengl and Mesa are for 3D (GPU=...): VirGL, and the
# drivers that draw it, d3d12 (the Windows GPU, in WSL) among them.
RUN apt-get update && apt-get install -y --no-install-recommends \
        qemu-system-x86 novnc websockify iproute2 iptables libpulse0 \
        qemu-system-modules-opengl libegl1 libegl-mesa0 libopengl0 libgbm1 libgl1-mesa-dri \
    && cd /tmp && apt-get download qemu-system-gui \
    && dpkg-deb -x qemu-system-gui_*.deb gui \
    && cp gui/usr/lib/x86_64-linux-gnu/qemu/audio-pa.so /usr/lib/x86_64-linux-gnu/qemu/ \
    && qemu-system-i386 -audiodev help | grep -qx pa \
    && qemu-system-i386 -device help | grep -q '"virtio-gpu-gl-pci"' \
    && qemu-system-i386 -device help | grep -q '"virtio-vga-gl"' \
    && rm -rf /tmp/gui /tmp/*.deb /var/lib/apt/lists/*

COPY --from=build /out/ /opt/kos/
COPY docker/entrypoint.sh /usr/local/bin/kos-run
RUN chmod +x /usr/local/bin/kos-run && mkdir -p /data

# Runtime knobs (see entrypoint.sh)
ENV KOS_VGA=auto \
    KOS_MEM=512 \
    KOS_ACCEL=tcg \
    KOS_NET=user \
    KOS_GPU=off

# 5900 = VNC, 6080 = noVNC (http://localhost:6080/vnc.html)
EXPOSE 5900 6080
VOLUME ["/data"]

ENTRYPOINT ["/usr/local/bin/kos-run"]
