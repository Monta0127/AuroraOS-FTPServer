#!/bin/sh
# Builds the FTP engine for the PC (POSIX sockets) so it can be tested with
# real FTP clients. Run host/test_ftp.py afterwards.
set -e
cd "$(dirname "$0")"
mkdir -p build
cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -O1 -g \
   -fsanitize=address,undefined -fno-omit-frame-pointer \
   -o build/ftpd_host host_main.c net_posix.c ../src/ftp.c
echo "built host/build/ftpd_host"
