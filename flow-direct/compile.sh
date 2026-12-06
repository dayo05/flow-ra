#!/bin/sh
set -eu
root=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd -P)
if [ -z "${LLVM_PREFIX:-}" ] && [ -d "$root/.llvm19" ]; then
    LLVM_PREFIX="$root/.llvm19"
    export LLVM_PREFIX
fi
if [ "$#" -gt 1 ]; then
    case "$2" in
        -*) source=$1; shift; set -- "$source" amd64 "$@" ;;
    esac
fi
exec python3 "$root/driver" "$@"
