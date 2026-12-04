#!/bin/sh
# Builds the PC test program for the self-update logic (src/autoupdate.c).
set -e
cd "$(dirname "$0")"
mkdir -p build
cc -std=gnu11 -Wall -Wextra -O1 -g -fsanitize=address,undefined \
   -o build/upd_test upd_test.c ../src/autoupdate.c ../src/sha256.c
echo "built host/build/upd_test"
