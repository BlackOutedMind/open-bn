# open-bn. Most targets run inside the open-bn-env Docker image (make env).
#
#   make build             compile and link build/bn.elf and the modules, build/modules/<name>.so, and
#                          compile the scripts into build/script.tar.gz (needs orig/bn-jpn.elf, see
#                          README.md); T=<target> builds only bn, one module or the scripts (script)
#   make compare REF=main  compare the objects with those built from another commit
#   make test PS2=<ip>     build the tests and run them on the PS2 at <ip> (docs/testing.md)
#   make deploy PS2=<ip>   build, then install the build on the PS2 at <ip> and restart it; P="bn top ..."
#                          installs only those parts (docs/building.md)
#   make kmod              build the kernel module kernel/usbpad into build/kmod/usbpad.o (USB pads)
#   make rollback PS2=<ip> put back on the PS2 at <ip> what the first deploy replaced, and restart it
#   make update PS2=<ip> PKG="<file.tar.gz> ..."
#                          install PSBBN update packages (Definitive Patch, language pack, channels)
#                          on the PS2 at <ip> over the network, without taking the drive out
#                          (docs/updating.md); make update-rollback / update-probe PS2=<ip>
#   make release          pack the build as an update for PSBBN's own System Update, into build/ota/
#                          (docs/ota.md); PUBLISH=1 also puts it on the branch ota for the console
#   make ota-config PS2=<ip> [URL=...] [PROXY=host:port] [BRANCH=ota-pr-N]  point the console's System Update
#                          at that update (BRANCH: the build of pull request N)
#   make ota-serve         serve the updates to the console over plain HTTP from this PC
#   make ssh PS2=<ip>      build the SSH server (dropbear) and install and start it on the PS2 at <ip>
#                          (docs/ssh.md); make ssh-build only builds it, into build/ssh/
#   make format            format src/ and tests/ with the pinned clang-format
DOCKER_USER = --user $(shell id -u):$(shell id -g) -e HOME=/tmp
# OPENBN_VERSION: the version of the build (tools/version.py), VERSION= when given
DOCKER = docker run --rm --platform linux/amd64 $(DOCKER_USER) -e OPENBN_VERSION="$(VERSION)" -v "$(CURDIR):/work" open-bn-env

.PHONY: build compare test kmod deploy rollback update update-rollback update-probe release ota-config ota-serve ssh ssh-build need-ps2 format format-check env venv need-buildx sony-gcc sony-binutils small kit headers bootstrap

## Build

# Check the formatting of src/ and tests/, then compile every unit and link build/bn.elf and the
# modules of config/modules/, and compile the scripts of src/bnx/ (tools/build.py); T="<target> ..."
# builds only those (bn, top, script, ...).
# fetch.py runs on the host because it needs the network (third-party libraries into build/dl/), and
# version.py because it needs git (the version shown in System Settings, build/gen/openbn_version.h).
build: format-check
	@python3 tools/fetch.py
	@OPENBN_VERSION="$(VERSION)" python3 tools/version.py >/dev/null
	@$(DOCKER) python3 tools/build.py $(T)

# Objects that differ from those built from the commit REF (default: main): the units a change touched.
REF ?= main
COMPARE_TREE = build/compare/$(shell echo '$(REF)' | tr -c 'A-Za-z0-9_.\n-' '_')
compare:
	@rm -rf $(COMPARE_TREE) && mkdir -p $(COMPARE_TREE)
	@git archive $(REF) | tar -x -C $(COMPARE_TREE)
	@$(DOCKER) python3 tools/compare.py $(REF)

# The tests in tests/, built against the objects of build (tools/test.py), run on the PS2 at PS2=<address>
# over telnet (tools/test_ps2.py, on the host: it needs the console and .venv from make venv).
test: build
	@[ -n "$(PS2)" ] || { echo "error: PS2=<address of the console> missing (see docs/testing.md)" >&2; exit 2; }
	@.venv/bin/python -c 'import telnetlib3' 2>/dev/null || { echo "error: no telnetlib3 in .venv: run make venv" >&2; exit 2; }
	@$(DOCKER) python3 tools/test.py
	@.venv/bin/python tools/test_ps2.py $(PS2)

# The kernel module of the USB pads (tools/build_kmod.py): the PS2 kernel headers are fetched on the
# host, the module is compiled in the container with the Sony gcc.
kmod:
	@python3 tools/build_kmod.py --fetch
	@$(DOCKER) python3 tools/build_kmod.py

# Install the build on the PS2 at PS2=<address> over telnet, keeping the installed files the first
# time (tools/deploy_ps2.py, on the host); P="<part> ..." installs only those (bn, script, usbpad, a module).
# The console restarts as from its menu when the running bn is of this tree (SIGUSR2), otherwise
# restart it from the menu: a reboot from the shell hangs PSBBN. NOREBOOT=1: no restart.
deploy: build need-ps2
	@.venv/bin/python tools/deploy_ps2.py $(PS2) $(P) $(if $(NOREBOOT),--no-reboot)

# Put back what the first deploy replaced (the .orig files and the page XMLs), and restart as deploy does.
rollback: need-ps2
	@.venv/bin/python tools/deploy_ps2.py $(PS2) --rollback $(if $(NOREBOOT),--no-reboot)

# Install PSBBN update packages on the PS2 at PS2=<address> over telnet (tools/update_ps2.py):
# PKG="<package> ..." in the order to apply them; NOREBOOT=1, ARGS="--user-data --map 4=/opt0".
update: need-ps2
	@[ -n "$(PKG)" ] || { echo "error: PKG=<update package> missing (see docs/updating.md)" >&2; exit 2; }
	@.venv/bin/python tools/update_ps2.py $(PS2) $(PKG) $(ARGS) $(if $(NOREBOOT),--no-reboot)

# Put back what the last make update replaced; restart the console from its menu.
update-rollback: need-ps2
	@.venv/bin/python tools/update_ps2.py $(PS2) --rollback $(ARGS) $(if $(NOREBOOT),--no-reboot)

# Show which partition the console has mounted where, before a first update.
update-probe: need-ps2
	@.venv/bin/python tools/update_ps2.py $(PS2) --probe

# The SSH server of the console: dropbear, built with the toolchain of bn (tools/build_ssh.py) into
# build/ssh/dropbearmulti, installed in /opt0/ssh/ and started (tools/deploy_ps2.py, no restart);
# bn starts it at every boot through /opt0/bn/autostart.sh, once a bn of this tree is deployed.
ssh-build:
	@python3 tools/fetch.py
	@python3 tools/build_ssh.py --fetch
	@$(DOCKER) python3 tools/build_ssh.py

ssh: ssh-build need-ps2
	@.venv/bin/python tools/deploy_ps2.py $(PS2) ssh --no-reboot

# Updates through PSBBN's own System Update (tools/ota.py, docs/ota.md). VERSION=, NOTES=<file>,
# PUBLISH=1 pushes build/ota/ alone to the branch ota (with --force) for jsDelivr.
release: build
	@python3 tools/ota.py release $(if $(VERSION),--version $(VERSION)) $(if $(NOTES),--notes $(NOTES)) $(if $(PUBLISH),--publish) $(if $(BRANCH),--branch $(BRANCH))

# Write the URL of the version list on the console (default: jsDelivr's copy of the branch ota);
# OFF=1 removes it, so that the System Update asks the Definitive Patch's server again.
ota-config: need-ps2
	@.venv/bin/python tools/ota.py config $(PS2) $(URL) $(if $(OFF),--off) $(if $(PROXY),--proxy $(PROXY)) $(if $(BRANCH),--branch $(BRANCH))

# Serve the branch ota to the console over plain HTTP (LOCAL=1: build/ota/ instead), on PORT=8080.
ota-serve:
	@python3 tools/ota.py serve --port $(or $(PORT),8080) $(if $(LOCAL),--local) $(if $(BRANCH),--branch $(BRANCH))

need-ps2:
	@[ -n "$(PS2)" ] || { echo "error: PS2=<address of the console> missing (see docs/building.md)" >&2; exit 2; }
	@.venv/bin/python -c 'import telnetlib3' 2>/dev/null || { echo "error: no telnetlib3 in .venv: run make venv" >&2; exit 2; }

# Format src/ and tests/ with the pinned clang-format (tools/format.py); build verifies it first.
format:
	@$(DOCKER) python3 tools/format.py

format-check:
	@$(DOCKER) python3 tools/format.py --check

## Toolchain setup

# Everything a new machine needs: the Docker image, Sony gcc and binutils, the Small compiler, the PS2 Linux Kit headers.
bootstrap: need-buildx env sony-gcc sony-binutils small kit headers
	@echo "bootstrap  done; build with: make build"

env:
	cd docker && docker build --platform linux/amd64 -t open-bn-env .

# Host-side tools in .venv (gitignored): the pinned clang-format, used by tools/format.py on the host
# (pre-commit hook, editor), whose version comes from tools/format.py; telnetlib3 for tools/test_ps2.py.
venv:
	@[ -x .venv/bin/python ] || python3 -m venv .venv
	@.venv/bin/pip install -q --disable-pip-version-check clang-format==$$(python3 tools/format.py --version) telnetlib3==5.0.3
	@echo "venv       $$(.venv/bin/clang-format --version)"

# docker build --output (sony-gcc, sony-binutils, small) needs BuildKit: the buildx plugin.
need-buildx:
	@docker buildx version >/dev/null 2>&1 || { echo "error: docker buildx not found; install it (Ubuntu/Mint: sudo apt install docker-buildx)" >&2; exit 2; }

sony-gcc: need-buildx
	cd docker && docker build --platform linux/amd64 -f Dockerfile.sonygcc --output=toolchain/sony .

sony-binutils: need-buildx
	cd docker && docker build --platform linux/amd64 -f Dockerfile.sonybinutils --output=toolchain/sonybinutils .

# The Small 2.1.0 compiler of the scripts (docker/small/README.md) into docker/toolchain/small/sc.
small: need-buildx
	cd docker && docker build --platform linux/amd64 -f Dockerfile.small --output=toolchain/small .

# glibc and kernel headers from the PS2 Linux Kit disc 2 (archive.org) into docker/kit/rootfs.
kit:
	@python3 tools/fetch_kit.py

headers:
	@$(DOCKER) sh tools/setup_cxx_headers.sh
