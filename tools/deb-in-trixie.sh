#!/bin/sh
#
# Fintan - The Full-Text Index
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#
# The deb workflow's steps (.github/workflows/deb.yml), in a debian:trixie container,
# from a git bundle at $REF: how a release's packages are built on an arm64 machine.
#
#   docker run --rm -v "$PWD:/work" -e REF=0.1.0 -e JOBS=2 debian:trixie sh /work/deb-in-trixie.sh
#
# with the bundle at /work/fintan.bundle; the packages are copied to /work/out.
set -eu
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends dpkg-dev debhelper git ca-certificates lintian curl >/dev/null
curl -fsSLo /etc/apt/sources.list.d/tomcully.sources https://tomcully.com/apt/tomcully.sources
apt-get update -qq
git clone -q "${BUNDLE:-/work/fintan.bundle}" /src
cd /src
git checkout -q "${REF:-develop}"
git config --global --add safe.directory /src
# The stack is pinned exactly; build-dep alone takes apt's newest candidate and then fails
# the pin, so the pinned versions go in first.
pins=$(sed -n 's/^ *\(libdannan-dev\|libdagda-dev\) (= \([^)]*\)),$/\1=\2/p' debian/control | sort -u)
apt-get install -y -qq $pins >/dev/null
apt-get build-dep -y -qq ./ >/dev/null
dpkg-query -W libdannan-dev libdagda-dev lugh-dev
case "$REF" in
    [0-9]*.[0-9]*.[0-9]*) export FINTAN_RELEASE="$REF" ;;
esac
DEB_BUILD_OPTIONS="parallel=${JOBS:-2}" nice -n 19 tools/build-deb.sh
# Each step on its own line: set -e does not stop at a failure left of &&.
lintian --fail-on error,warning build-deb/*.changes
echo "lintian clean"
apt-get install -y -qq ./build-deb/*.deb >/dev/null
echo "installed"
fintand --version
mkdir -p /work/out
cp build-deb/* /work/out/
ls -l /work/out
