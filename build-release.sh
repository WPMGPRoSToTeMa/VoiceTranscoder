#!/bin/bash
#
# Builds the Linux module, runs its tests and packs release/VoiceTranscoder_<version>.zip.
# It runs in a container of Debian 10: a newer system would build a module that asks for a newer glibc.
#
#   docker run --rm -v "$PWD:/src" debian:10-slim bash /src/build-release.sh
#
# From Git Bash on Windows with MSYS_NO_PATHCONV=1 in front of it.
set -euo pipefail

# 2017RC5 loads on every server with this glibc, newer versions have to do the same
MAX_GLIBC=2.4
SRC=$(cd "$(dirname "$0")" && pwd)
BUILD=/tmp/build

version=$(sed -n 's/.*VOICETRANSCODER_VERSION\[\] = "\([^"]*\)".*/\1/p' "$SRC/VoiceTranscoderAPI.h")
if ! tr -d '\r' < "$SRC/CHANGELOG.md" | grep -xF "## $version" > /dev/null; then
	echo "CHANGELOG.md has no section '## $version'"
	exit 1
fi

echo "==== tools"
export DEBIAN_FRONTEND=noninteractive
# Debian 10 is only in the archive any more
cat > /etc/apt/sources.list <<-END
	deb http://archive.debian.org/debian buster main
	deb http://archive.debian.org/debian-security buster/updates main
END
for attempt in 1 2 3; do
	if apt-get -o Acquire::Check-Valid-Until=false -o Acquire::Retries=3 update -qq &&
		apt-get -o Acquire::Retries=3 install -y -qq --no-install-recommends g++-multilib make cmake binutils zip > /dev/null; then
		break
	fi
	[ "$attempt" -lt 3 ] || exit 1
	sleep $((attempt * 20))
done

echo "==== build"
cmake -S "$SRC" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_TOOLCHAIN_FILE="$SRC/linux-i686-gcc-noGNUunique-gold-static-excludeSTDexport-oldGLIBC-noPIC-hidden-ipo-sections.cmake"
make -C "$BUILD" -j"$(nproc)" VoiceTranscoder Tests

echo "==== tests"
"$BUILD/Tests"

echo "==== check of the module"
module="$BUILD/VoiceTranscoder.so"
readelf -h "$module" | grep "Intel 80386"
for function in GiveFnptrsToDll Meta_Query Meta_Attach Meta_Detach GetEntityAPI2 GetEntityAPI2_Post; do
	nm -D --defined-only "$module" | grep " T $function$" || { echo "$function is not exported"; exit 1; }
done
ldd -r "$module" > "$BUILD/ldd.txt" 2>&1
if grep -i "undefined symbol\|not found" "$BUILD/ldd.txt"; then
	exit 1
fi
glibc=$(objdump -T "$module" | grep -o 'GLIBC_[0-9.]*' | sed 's/GLIBC_//' | sort -uV | tail -1)
echo "needs glibc $glibc"
if [ "$(printf '%s\n' "$glibc" "$MAX_GLIBC" | sort -V | tail -1)" != "$MAX_GLIBC" ]; then
	echo "that is newer than $MAX_GLIBC"
	exit 1
fi

echo "==== package"
folder="$BUILD/package/addons/VoiceTranscoder"
mkdir -p "$folder" "$SRC/release"
cp "$module" "$SRC/VoiceTranscoder.cfg" "$folder/"
chmod 755 "$folder/VoiceTranscoder.so"
rm -f "$SRC/release/"*
(cd "$BUILD/package" && zip -qr "$SRC/release/VoiceTranscoder_$version.zip" addons)
(cd "$SRC/release" && sha256sum *.zip > SHA256SUMS && cat SHA256SUMS)
echo "$version" > "$SRC/release/version"
