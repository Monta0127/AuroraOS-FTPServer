#!/bin/sh
# Starts the update server for the console. Leave it running in a terminal; every
# ./build.sh puts the new build in dist/ and the console picks it up the next
# time FTP Server starts.
cd "$(dirname "$0")/.."
exec python3 tools/update_server.py "$@"
