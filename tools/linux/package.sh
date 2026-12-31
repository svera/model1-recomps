#!/bin/sh
# Builds the x86-64 Linux package (the Steam Deck's SteamOS included) in Valve's Steam Runtime 3 "sniper"
# SDK container, so the binary runs against the libraries every Steam install has.
#
#   tools/linux/package.sh [game ...]   ->  build/linux/<game>/<RELEASE_NAME>-linux.tar.gz
#                                           (VirtuaRacingRefueled-linux.tar.gz)
#
# With no game named, every game enabled in tools/release/games.sh is built (currently VR, SWA and Wing War; settings:
# tools/games/<game>/release/game.sh).
#
# Needs Docker able to run linux/amd64 images. Packages contain no ROMs: each reads the player's own
# MAME set (vr.zip) when it starts.
# M1_PACK=1 also builds the combined pack and AppImage. The AppImage tool needs native x86-64 Linux;
# Docker Desktop's Rosetta emulation on Apple silicon cannot execute its type-2 AppImage.
set -e
cd "$(dirname "$0")/../.."
. tools/release/games.sh
. tools/release/deps.sh
release_games "$@"
release_pack_games
release_deps                  # (fetched here: the container may have no network tools)
if [ "${M1_PACK:-}" = 1 ]; then
	release_fetch https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage \
		appimagetool-x86_64.AppImage ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
	release_fetch https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64 \
		appimage-runtime-x86_64 2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d
	release_fetch https://raw.githubusercontent.com/AppImage/type2-runtime/20251108/LICENSE \
		appimage-runtime-LICENSE.txt aa154fc9070614bbe7921f89db11efd1dba7a1f3a41685958110e2230f9c0ca1
fi
tools/release/licenses.sh     # build/LICENSES.txt
IMG=registry.gitlab.steamos.cloud/steamrt/sniper/sdk:latest
# the menu's version and date, from git here (the container may have no git)
M1_VERSION=${M1_VERSION:-$(git describe --tags --always 2>/dev/null || echo dev)}   # (M1_VERSION=v1.1.11 for a release)
M1_DATE=$(git log -1 --format=%cd --date=format:'%b %-d %Y' 2>/dev/null)
M1_COMMIT=$(git rev-parse --short HEAD 2>/dev/null)
docker run --rm --platform linux/amd64 -e M1_VERSION="$M1_VERSION" -e M1_DATE="$M1_DATE" -e M1_COMMIT="$M1_COMMIT" -e LINUX_FAST="$LINUX_FAST" -e M1_PACK="${M1_PACK:-}" -e GAMES="$GAMES" -v "$PWD":/src -w /src "$IMG" bash tools/linux/container.sh
