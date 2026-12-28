#!/bin/sh
# Fetch the QEMU base tree for the Thomson port.
set -eu
here=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$here"

VERSION=v11.1.4

if [ -d upstream/.git ]; then
    echo "upstream/ already present; nothing to do"
    exit 0
fi

git clone --depth 1 --branch "$VERSION" \
    https://gitlab.com/qemu-project/qemu.git upstream
cd upstream
git checkout -b thomson
echo "QEMU $VERSION cloned in $(pwd) on branch thomson"
echo "Next: ../scripts/apply.sh"
