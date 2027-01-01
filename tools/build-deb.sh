#!/bin/sh
#
# Fintan - The Full-Text Index
#
# Copyright (C) 2026 Tom Cully <mail@tomcully.com>
# Licensed under the GNU GPLv3 - see <https://www.gnu.org/licenses/gpl-3.0.html>
#
# Builds the Debian packages (libfintan<version>, libfintan-dev, fintand,
# fintand-auth-lugh and debug symbols) on Debian trixie from a git checkout,
# natively for the machine's architecture, with the Dannan and Dagda packages the
# gate ran on installed (debian/control names them exactly). The packages are
# written to build-deb/.
#
#   sudo apt install dpkg-dev && sudo apt build-dep ./
#   tools/build-deb.sh [dpkg-buildpackage options]
#
# The version comes from `git describe`: the tag 0.1.0 gives 0.1.0, and a build
# three commits later 0.1.0+git3.gabc1234; where no tag is reachable (develop),
# the tree's version and the commit, 0.1.0+git.gabc1234. Uncommitted changes add
# .dirty. DEB_BUILD_OPTIONS=nocheck skips the tests.
#
# FINTAN_RELEASE=0.1.0 builds a release's packages from a tree that differs from
# its tag only in packaging (debian/, this script, .github/), so the code is
# exactly the tag's: a packaging fix after the tag goes on a deb/0.1.0 branch.

set -eu

top=$(git rev-parse --show-toplevel)
cd "$top"

project=$(sed -nE 's/^project\(fintan VERSION ([0-9]+\.[0-9]+\.[0-9]+).*/\1/p' CMakeLists.txt)

if [ -n "${FINTAN_RELEASE:-}" ]; then
    if ! git rev-parse -q --verify "refs/tags/$FINTAN_RELEASE" >/dev/null; then
        echo "build-deb.sh: there is no tag $FINTAN_RELEASE" >&2
        exit 1
    fi
    if ! git diff --quiet "refs/tags/$FINTAN_RELEASE" -- . ':!debian' ':!tools/build-deb.sh' ':!.github'; then
        echo "build-deb.sh: the tree differs from $FINTAN_RELEASE outside its packaging" >&2
        exit 1
    fi
    describe="$FINTAN_RELEASE, packaged at $(git describe --tags --always)"
    version=$FINTAN_RELEASE
elif describe=$(git describe --tags --match '[0-9]*.[0-9]*.[0-9]*' --dirty 2>/dev/null); then
    version=$(echo "$describe" | sed -E 's/-([0-9]+)-g([0-9a-f]+)/+git\1.g\2/; s/-dirty$/.dirty/')
else
    describe=$(git describe --always --dirty)
    version="$project+git.g$(echo "$describe" | sed -E 's/-dirty$/.dirty/')"
fi

# The SONAME is the whole version, and the library's package is named for it.
library=$(sed -n 's/^Package: \(libfintan[0-9].*\)/\1/p' debian/control)
if [ "$library" != "libfintan$project" ]; then
    echo "build-deb.sh: debian/control names $library and CMakeLists.txt says $project (libfintan$project)" >&2
    exit 1
fi
case "$version" in
    *+git*) ;;
    "$project" | "$project".dirty) ;;
    *)
        echo "build-deb.sh: the tag says $describe and CMakeLists.txt says $project" >&2
        exit 1
        ;;
esac

# The pins in CMakeLists.txt are the versions debian/control asks for.
for pin in DANNAN:libdannan-dev DAGDA:libdagda-dev; do
    minimum=$(sed -nE "s/^set\(FINTAN_${pin%%:*}_MINIMUM ([0-9.]+)\)/\1/p" CMakeLists.txt)
    if ! grep -qx " ${pin#*:} (= $minimum)," debian/control; then
        echo "build-deb.sh: debian/control does not ask for ${pin#*:} (= $minimum), CMakeLists.txt's pin" >&2
        exit 1
    fi
done

case " ${DEB_BUILD_OPTIONS:-} " in
    *" parallel="*) ;;
    *) export DEB_BUILD_OPTIONS="${DEB_BUILD_OPTIONS:+$DEB_BUILD_OPTIONS }parallel=$(nproc)" ;;
esac

cat >debian/changelog <<END
fintan ($version) trixie; urgency=medium

  * Built from $describe.

 -- tomdionysus <tomdionysus@users.noreply.github.com>  $(date -R)
END

dpkg-buildpackage -us -uc -b "$@"

mkdir -p build-deb
for f in ../libfintan*_"$version"_*.deb ../fintand*_"$version"_*.deb ../fintan_"$version"_*.buildinfo ../fintan_"$version"_*.changes; do
    if [ -e "$f" ]; then mv "$f" build-deb/; fi
done
ls -l build-deb/*"$version"*
