#!/bin/sh
# Builds the FTP server with src/net_aurora.c (the console's network layer)
# over a simulated ARM11 core (sim_core.c), for testing on a PC.
# It needs the AuroraOS headers: ../../AuroraOS (or set AURORA_ROOT).
set -e
cd "$(dirname "$0")"
AURORA="${AURORA_ROOT:-../../AuroraOS}"
mkdir -p build
cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -O1 -g \
   -fsanitize=address,undefined -fno-omit-frame-pointer \
   -DFTPD_SIM -I../src -idirafter "$AURORA/sdk/include" -idirafter "$AURORA/include" \
   -o build/ftpd_sim host_main.c sim_core.c ../src/net_aurora.c ../src/ftp.c
echo "built host/build/ftpd_sim"
