#!/usr/bin/env bash
# PQCH: the built-in miners keep every thread hashing across a RandomX key change (fast mode).
#
#   tests/pqch/regtest_key_change.sh <dir with pqchd and pqch-cli> <pqch-pool binary> [threads]
#
# The RandomX key changes every 4096 blocks, 64 blocks late (first change at height 4160). On 2 Dec 2026,
# at mainnet block 8256, most miner threads of the pool nodes stopped for good after the dataset rebuild:
# the few threads hashing under the dataset's shared lock never let the others take it exclusively. This
# test mines regtest up to just before the change, runs the pool in fast mode across it, and checks that
# after the change every miner thread still uses the CPU and the pool still finds blocks.
set -euo pipefail

BIN=${1:?pqchd directory}
POOL=${2:?pqch-pool binary}
THREADS=${3:-4}
RPC_PORT=${RPC_PORT:-49564}
DIR=$(mktemp -d)
trap '[ -n "${PID:-}" ] && kill "$PID" 2>/dev/null; "$BIN/pqch-cli" -regtest -datadir="$DIR" -rpcport="$RPC_PORT" stop >/dev/null 2>&1 || true; sleep 2; rm -rf "$DIR"' EXIT

"$BIN/pqchd" -regtest -datadir="$DIR" -daemon -listen=0 -rpcport="$RPC_PORT" >/dev/null
for _ in $(seq 1 120); do [ -s "$DIR/regtest/.cookie" ] && break; sleep 0.5; done
cli() { "$BIN/pqch-cli" -regtest -datadir="$DIR" -rpcport="$RPC_PORT" -rpcwait "$@"; }
cli createwallet w >/dev/null
A=$(cli getnewaddress)
# up to 4150: the pool mines the last blocks before the change and the first ones after it
for _ in $(seq 1 83); do cli generatetoaddress 50 "$A" >/dev/null; done
echo "regtest at height $(cli getblockcount)"

M=$(cli getnewaddress)
MINERS=$M
for _ in $(seq 2 "$THREADS"); do MINERS="$MINERS,$M"; done
"$POOL" --pqch-pool "127.0.0.1:$RPC_PORT" "$DIR/regtest/.cookie" "$MINERS" --fast \
	--share-time 2 --min-diff 20 --seconds 900 --log "$DIR/pool.jsonl" > "$DIR/pool.out" 2>&1 &
PID=$!

# wait for the chain to pass the key change and a few blocks more
for _ in $(seq 1 600); do
	h=$(cli getblockcount)
	[ "$h" -ge 4170 ] && break
	kill -0 "$PID" 2>/dev/null || { tail -20 "$DIR/pool.out"; echo "FAIL: the pool stopped"; exit 1; }
	sleep 1
done
[ "$h" -ge 4170 ] || { echo "FAIL: stuck at height $h"; exit 1; }
echo "height $h: the key changed at 4160"

# CPU time of each miner thread over 10 s (the miner threads are the busiest ones)
ticks() { for t in /proc/"$PID"/task/*; do awk '{print $14 + $15}' "$t/stat"; done; }
before=$(ticks); sleep 10; after=$(ticks)
busy=$(paste <(echo "$before") <(echo "$after") | awk '$2 - $1 > 300 {n++} END {print n + 0}') # > 3 s of 10
echo "threads busy over 10 s: $busy (miner threads: $THREADS)"
h2=$(cli getblockcount)
[ "$busy" -ge "$THREADS" ] || { echo "FAIL: only $busy of $THREADS miner threads are hashing after the key change"; exit 1; }
[ "$h2" -gt "$h" ] || { echo "FAIL: no block found after the key change ($h)"; exit 1; }
echo "regtest_key_change: OK - all $THREADS miner threads hashing after the RandomX key change, blocks up to $h2"
