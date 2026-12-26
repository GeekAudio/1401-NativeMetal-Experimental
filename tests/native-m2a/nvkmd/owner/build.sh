#!/bin/sh
set -eu
umask 077
exec /usr/bin/python3 -I -B "$(dirname "$0")/build.py" "$@"
