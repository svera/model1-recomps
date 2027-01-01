#!/bin/bash
# Assemble the three already-built desktop packages as a RecompLauncher pack.
set -e
cd "$(dirname "$0")/../.."
. tools/release/games.sh
platform=${1:?usage: pack.sh mac|win|linux}
case "$platform" in mac|win|linux) ;; *) echo "unknown platform: $platform" >&2; exit 2 ;; esac

D="$PWD/build/$platform"
P="$D/model1-pack"
rm -rf "$P"
mkdir -p "$P/games"
for G in vr swa wingwar; do
	release_game "$G"
	case "$platform" in
		mac) source="$D/$G/$TITLE" ;;
		*) source="$D/$G/$FILE" ;;
	esac
	[ -d "$source" ] || { echo "missing package: $source" >&2; exit 1; }
	dest="$P/games/$G"
	mkdir -p "$dest"
	cp "$source/README.txt" "$source/LICENSES.txt" "$dest/"
	case "$platform" in
		mac) cp -R "$source/$TITLE.app" "$dest/" ;;
		win)
			cp "$source/$FILE.exe" "$source/SDL3.dll" "$dest/"
			cp -R "$source/assets" "$dest/"
			;;
		linux)
			cp "$source/$G" "$source/$FILE.sh" "$dest/"
			cp -R "$source/assets" "$source/lib" "$dest/"
			[ -z "$PNG" ] || cp "$source/icon.png" "$dest/"
			mkdir -p "$dest/roms"
			[ -z "$ROMS_README" ] || cp "$source/roms/README.txt" "$dest/roms/"
			;;
	esac
done
cp tools/release/recomplauncher.json "$P/"
cp tools/release/pack-README.txt "$P/README.txt"
cp build/LICENSES.txt "$P/"

case "$platform" in
	win)
		T=x86_64-w64-mingw32
		printf '1 ICON "%s"\n' "$PWD/assets/pack/Model1Recomp.ico" > "$D/pack-icon.rc"
		$T-windres "$D/pack-icon.rc" -O coff -o "$D/pack-icon.o"
		$T-g++ -std=c++20 -O2 -Wall -I"$D/sdl/include" tools/release/pack_starter.cpp \
			-o "$P/Model1Recomp.exe" "$D/pack-icon.o" "$D/sdl/lib/libSDL3.dll.a" -mwindows -static
		$T-strip "$P/Model1Recomp.exe"
		cp "$D/sdl/bin/SDL3.dll" "$P/"
		rm -f "$D/Model1Recomp-pack-Windows-x64.zip"
		(cd "$P" && zip -qr "$D/Model1Recomp-pack-Windows-x64.zip" .)
		;;
	mac)
		APP="$P/Model1Recomp.app"
		mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
		cp assets/pack/Model1Recomp.icns "$APP/Contents/Resources/"
		L="$D/libs"
		FW=('-Wl,-framework,CoreMedia' '-Wl,-framework,CoreVideo' '-Wl,-framework,Cocoa'
			'-Wl,-weak_framework,UniformTypeIdentifiers' '-Wl,-framework,IOKit' '-Wl,-framework,ForceFeedback'
			'-Wl,-framework,Carbon' '-Wl,-framework,CoreAudio' '-Wl,-framework,AudioToolbox'
			'-Wl,-framework,AVFoundation' '-Wl,-framework,Foundation' '-Wl,-framework,GameController'
			'-Wl,-framework,Metal' '-Wl,-framework,QuartzCore' '-Wl,-weak_framework,CoreHaptics')
		for A in arm64 x86_64; do
			clang++ -x objective-c++ -std=c++20 -O2 -arch "$A" -mmacosx-version-min=11.0 -I"$L/include" \
				tools/release/pack_starter.cpp -x none "$L/lib/libSDL3.a" "${FW[@]}" -liconv -o "$D/pack-starter-$A"
		done
		lipo -create "$D/pack-starter-arm64" "$D/pack-starter-x86_64" -output "$APP/Contents/MacOS/Model1Recomp"
		cat > "$APP/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleName</key><string>Model 1 Recomp</string>
<key>CFBundleExecutable</key><string>Model1Recomp</string>
<key>CFBundleIconFile</key><string>Model1Recomp.icns</string>
<key>CFBundleIdentifier</key><string>recomp.model1.pack</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>LSMinimumSystemVersion</key><string>11.0</string>
</dict></plist>
PLIST
		codesign --force --deep -s - "$APP"
		rm -f "$D/Model1Recomp-pack-macOS-universal.zip"
		(cd "$P" && ditto -c -k --norsrc . "$D/Model1Recomp-pack-macOS-universal.zip")
		;;
	linux)
		cp build/deps/appimage-runtime-LICENSE.txt "$P/APPIMAGE-LICENSE.txt"
		g++-14 -std=c++20 -O2 -Wall -I"$D/sdl/include" tools/release/pack_starter.cpp \
			-L"$D/sdl/lib" -lSDL3 '-Wl,-rpath,$ORIGIN/games/vr/lib' -o "$P/Model1Recomp"
		cat > "$P/AppRun" <<'APP'
#!/bin/sh
HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
exec "$HERE/Model1Recomp" "$@"
APP
		chmod +x "$P/AppRun"
		cp assets/pack/icon.png "$P/model1-recomp.png"
		cat > "$P/model1-recomp.desktop" <<'DESKTOP'
[Desktop Entry]
Type=Application
Name=Model 1 Recomp
Exec=Model1Recomp
Icon=model1-recomp
Categories=Game;
DESKTOP
		tar czf "$D/Model1Recomp-pack-Linux-x86_64.tar.gz" -C "$P" .
		chmod +x build/deps/appimagetool-x86_64.AppImage
		rm -f "$D/Model1Recomp-pack-Linux-x86_64.AppImage"
		ARCH=x86_64 APPIMAGE_EXTRACT_AND_RUN=1 build/deps/appimagetool-x86_64.AppImage \
			--runtime-file build/deps/appimage-runtime-x86_64 \
			"$P" "$D/Model1Recomp-pack-Linux-x86_64.AppImage"
		;;
esac
