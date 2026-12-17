#!/bin/sh
set -eu
cd "$(dirname "$0")"
make -s lulinux
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
echo '1. Stream 100000 bytes through a 4 KiB pipe into a virtual file'
./lulinux "$tmp/disk" <<'LULU'
mkdir lab
gen 100000 | upper > /lab/data
stat /lab/data
exit
LULU
echo '2. Restart, remount and count the stored bytes'
./lulinux "$tmp/disk" <<'LULU'
bytes < /lab/data
exit
LULU
echo '3. Compare three CPU-bound jobs. TICKS counts preemptions.'
./lulinux "$tmp/disk" <<'LULU'
nice -1 busy 0 &
nice 0 busy 0 &
nice 1 busy 0 &
sleep 1000
ps
kill 2
kill 3
kill 4
wait
exit
LULU
echo '4. Look for a zombie under its parent and a sleeping orphan under PID 1'
./lulinux "$tmp/disk" <<'LULU'
zombie 500 &
orphan 500 &
sleep 100
ps
wait
exit
LULU
