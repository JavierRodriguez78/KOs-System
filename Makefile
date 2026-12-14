# KOs-System — Docker helpers
#
# The kernel itself is built with CMake (see kernel/README.cmake.md).
# These targets build a Docker image that compiles the OS from source and
# runs it in QEMU, viewable in the browser (noVNC) or with a VNC client.
#
#   make docker-build              Build the image
#   make docker-run                Run in the background, then open
#                                  http://localhost:6080/vnc.html?autoconnect=1&resize=scale
#   make docker-run PERSIST=1      Keep the data disk in a Docker volume between runs
#   make docker-run CPUS=8         Processors for the guest (default 4, max 16)
#   make docker-run VGA=std        Plain VGA instead of the VMware SVGA GPU backend
#   make docker-run KVM=1          Use /dev/kvm (experimental: boot hangs in e1000 today)
#   make docker-run NET=tap        Routed NAT instead of QEMU user-mode networking, so
#                                  traceroute shows real hops (needs NET_ADMIN + /dev/net/tun)
#   make docker-run AUDIO=pa       Intel HDA played through the host's PulseAudio
#                                  (WSLg on Windows, PulseAudio or PipeWire on Linux).
#                                  The default, AUDIO=auto, does this when it finds the
#                                  host's sound socket and is AUDIO=none otherwise
#   make docker-run AUDIO=wav      Intel HDA with its output in output/kos-audio.wav
#                                  (written completely on docker-stop). AUDIO=none has
#                                  the card but discards the sound (noVNC carries none);
#                                  AUDIO=off removes the card
#   make docker-run AUDIO=wav AUDIO_TEST=440:1000
#                                  ... and KOs plays that tone once at boot
#   make docker-logs               Follow the serial console
#   make docker-stop               Stop the container
#   make docker-reset              Delete the persistent data volume
#
# Ports are bound to 127.0.0.1 only: VNC has no password.

IMAGE       ?= kos-system
CONTAINER   ?= kos
NOVNC_PORT  ?= 6080
VNC_PORT    ?= 5900
VGA         ?= vmware
MEM         ?= 512
CPUS        ?= 4
PERSIST     ?= 0
KVM         ?= 0
NET         ?= user
VOLUME      ?= kos-data
AUDIO       ?= auto
AUDIO_TEST  ?=
# The host's PulseAudio socket: WSLg's on Windows, else the user's own
PULSE_SOCKET ?= $(firstword $(wildcard /mnt/wslg/PulseServer $(XDG_RUNTIME_DIR)/pulse/native /run/user/$(shell id -u)/pulse/native))
PULSE_COOKIE ?= $(firstword $(wildcard $(HOME)/.config/pulse/cookie))
AUDIO_OUT   ?= $(CURDIR)/output

DOCKER      ?= docker

RUN_OPTS := --rm -d --name $(CONTAINER) \
	-p 127.0.0.1:$(NOVNC_PORT):6080 \
	-p 127.0.0.1:$(VNC_PORT):5900 \
	-e KOS_VGA=$(VGA) -e KOS_MEM=$(MEM) -e KOS_CPUS=$(CPUS) -e KOS_NET=$(NET)

ifeq ($(PERSIST),1)
RUN_OPTS += -v $(VOLUME):/data
endif

# NET=tap: QEMU plugs into a tap device and the container routes/NATs it.
ifeq ($(NET),tap)
RUN_OPTS += --cap-add NET_ADMIN --device /dev/net/tun --sysctl net.ipv4.ip_forward=1
endif

# Audio: an Intel HDA card is there by default. AUDIO=pa plays it through the
# host's PulseAudio (the socket is mounted in the container), AUDIO=none
# discards it, AUDIO=wav writes it to $(AUDIO_OUT)/kos-audio.wav, AUDIO=off
# removes the card. AUDIO=auto is pa when the host has a sound socket.
ifeq ($(AUDIO),auto)
override AUDIO := $(if $(PULSE_SOCKET),pa,none)
endif
RUN_OPTS += -e KOS_AUDIO=$(AUDIO)
ifeq ($(AUDIO),pa)
ifeq ($(PULSE_SOCKET),)
$(error AUDIO=pa: no PulseAudio socket found; pass PULSE_SOCKET=/path/to/pulse/native)
endif
RUN_OPTS += -v $(PULSE_SOCKET):/run/kos-pulse/native
ifneq ($(PULSE_COOKIE),)
RUN_OPTS += -v $(PULSE_COOKIE):/run/kos-pulse/cookie:ro -e PULSE_COOKIE=/run/kos-pulse/cookie
endif
endif
ifeq ($(AUDIO),wav)
RUN_OPTS += -v $(AUDIO_OUT):/out
endif
ifneq ($(AUDIO_TEST),)
RUN_OPTS += -e KOS_AUDIO_TEST=$(AUDIO_TEST)
endif

# QEMU runs with TCG like the project's qemu targets; KVM is opt-in.
ifeq ($(KVM),1)
RUN_OPTS += --device /dev/kvm -e KOS_ACCEL=kvm
endif

.PHONY: docker-build docker-run docker-stop docker-logs docker-restart docker-reset docker-help

docker-help:
	@sed -n '3,26p' Makefile

docker-build:
	$(DOCKER) build -f docker/Dockerfile -t $(IMAGE) .

docker-run:
	$(DOCKER) run $(RUN_OPTS) $(IMAGE)
	@echo ""
	@echo "KOs is booting (~40 s). Open:"
	@echo "  http://localhost:$(NOVNC_PORT)/vnc.html?autoconnect=1&resize=scale"
	@echo "or a VNC client on localhost:$(VNC_PORT). Login: root / root"
	@echo "Audio: $(AUDIO)$(if $(filter pa,$(AUDIO)), (through $(PULSE_SOCKET)),)"

docker-stop:
	-$(DOCKER) stop $(CONTAINER)

docker-restart: docker-stop docker-run

docker-logs:
	$(DOCKER) logs -f $(CONTAINER)

docker-reset:
	-$(DOCKER) volume rm $(VOLUME)
