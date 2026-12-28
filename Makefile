# Convenience targets around the shell scripts.
#   make build     build qemu-system-6809 in the dev container
#   make test      run every test (tests/run_all.sh)
#   make install   install launchers and binary (PREFIX=~/.local)
#   make clean     remove the QEMU build directory
PREFIX ?= $(HOME)/.local

.PHONY: build test install clean

build:
	qemu-thomson/scripts/build.sh

test: build
	tests/run_all.sh

install: build
	./install.sh --prefix "$(PREFIX)"

clean:
	rm -rf qemu-thomson/upstream/build
