#!/bin/sh
# SPDX-License-Identifier: MIT
# Rejects a generated checklist site that still holds a template placeholder
# such as an upper-case name between two at signs.
# Usage: check_nvos_placeholders.sh <site directory>
# Exit 0: none found. 1: placeholders found. 2: nothing could be checked.
set -u
[ $# -eq 1 ] || { echo "usage: $0 <site directory>" >&2; exit 2; }
[ -d "$1" ] && [ -n "$(find "$1" -type f -print | head -n 1)" ] ||
    { echo "placeholder check: no files under $1" >&2; exit 2; }
# -o keeps the report readable: the site's files have very long lines.
found=$(grep -rnoE '@[A-Z_]+@' -- "$1")
status=$?
case $status in
    0) echo "placeholder check: unfilled placeholders (file:line:text):" >&2
       printf '%s\n' "$found" | sort | uniq -c >&2
       exit 1 ;;
    1) echo "placeholder check: none found" ; exit 0 ;;
    *) echo "placeholder check: grep failed ($status)" >&2; exit 2 ;;
esac
