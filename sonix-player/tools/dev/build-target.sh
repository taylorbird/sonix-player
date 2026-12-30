#!/bin/sh
# Builds the device binary (sonix_player, plus sonix_launch) in the dev
# container and copies them to sonix-player/build_test/.
#
# The build runs on a Docker volume (sonix-build), not on the checkout: glibc,
# built as part of the toolchain, writes files whose names differ only in case
# (stamp.os, stamp.oS), which a case-insensitive disk -- the macOS default --
# merges into one. The first run builds the toolchain and takes a long time;
# later runs only copy the sources across and rebuild what changed.
#
# Usage: sonix-player/tools/dev/build-target.sh   (from anywhere)
set -e
repo=$(cd "$(dirname "$0")/../../.." && pwd)
# Shown after the build number in About, so the build running on a player can
# be told from the installed one. "-dirty" marks uncommitted changes.
build_id=$(git -C "$repo" describe --always --dirty)

docker run --rm -e SONIX_BUILD_ID="$build_id" -v "$repo":/src -v sonix-build:/build sonix-dev sh -c '
	set -e
	mkdir -p /build/sonix
	cd /src
	git -c safe.directory="*" ls-files -z --cached --others --exclude-standard |
		rsync -a --from0 --files-from=- /src/ /build/sonix/
	# The Makefile compiles every .c under src/, so a file deleted or renamed
	# in the checkout must go from the copy too. src/ holds no build output.
	rsync -a --delete /src/sonix-player/src/ /build/sonix/sonix-player/src/
	cd /build/sonix/sonix-player
	# make does not see a change of flags; the one file that uses the id must
	# be rebuilt for each build.
	touch src/gui/settings/systempage.c
	make target -j"$(nproc)"
	mkdir -p /src/sonix-player/build_test
	cp sonix_player sonix_launch /src/sonix-player/build_test/
'
echo "Device binary: $repo/sonix-player/build_test/sonix_player (build $build_id)"
