#!/bin/sh
#	$NetBSD$
#
# Fetch the sources of the programs in this directory that are not part
# of the NetBSD tree, check them against the checksums below and unpack
# them:
#
#	fetch.sh directory
#
# "make fetch" in this directory runs it with the object directory,
# which is where the makefiles of the programs look.  Needs curl and
# sha256sum.

set -e
dir=${1:?usage: fetch.sh directory}
mkdir -p "$dir/distfiles"
cd "$dir"

# name of the unpacked directory, file to keep the download in, sha256, URL
while read -r name file sum url; do
	[ -n "$name" ] || continue
	if [ ! -f "distfiles/$file" ]; then
		echo "fetch $url"
		curl -sSL -o "distfiles/$file.tmp" "$url"
		mv "distfiles/$file.tmp" "distfiles/$file"
	fi
	if ! echo "$sum  distfiles/$file" | sha256sum -c - >/dev/null; then
		echo "$file: checksum mismatch" >&2
		exit 1
	fi
	rm -rf "$name" "$name.tmp"
	mkdir "$name.tmp"
	# every archive has one top-level directory: drop it
	tar -xzf "distfiles/$file" -C "$name.tmp" --strip-components 1
	mv "$name.tmp" "$name"
	echo "$name: ok"
done <<LIST
lrzsz		lrzsz-0.12.20.tar.gz	c28b36b14bddb014d9e9c97c52459852f97bd405f89113f30bee45ed92728ff1	https://www.ohse.de/uwe/releases/lrzsz-0.12.20.tar.gz
LIST

: > .fetched
