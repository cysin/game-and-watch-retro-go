#!/bin/bash -e

if [ -z $2 ]; then
	echo "Usage: $(basename $0) <file list> <rom directory> [<rom directory>] ..."
	exit 1
fi

filelist="$1"

TMPFILE=$(mktemp build/hashes.XXXXXX)
if [[ ! -e $TMPFILE ]]; then
	echo "Can't create tempfile!"
	exit 1
fi

dirs=()
for d in "${@:2}"; do
	[ -d "$d" ] && dirs+=("$d")
done
if [ ${#dirs[@]} -gt 0 ]; then
	find "${dirs[@]}" -type f \( -iname \*.nes -o -iname \*.fds -o -iname \*.nsf -o -iname \*.cps1x -o -iname \*.mvsx -o -iname \*.snesx -o -iname \*.sfc -o -iname \*.smc -o -iname \*.mdx -o -iname \*.md -o -iname \*.smd -o -iname \*.gen -o -iname \*.bin -o -iname \*.zip -o -iname \*.cht -o -iname \*.ggcodes \) | sort > "${TMPFILE}"
else
	: > "${TMPFILE}"
fi
#find ${@:2} -type f | sort > "${TMPFILE}" 2> /dev/null

if ! diff -q ${TMPFILE} ${filelist} > /dev/null 2> /dev/null; then
    echo "Updating file list ${filelist}"
	cp -f "${TMPFILE}" "${filelist}"
fi

rm -f "${TMPFILE}"
