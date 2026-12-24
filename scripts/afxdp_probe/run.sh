#!/bin/bash
# Shows whether this machine can receive UDP packets through AF_XDP between two network namespaces. Needs root.
set -euo pipefail
source=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
clang-18 -O2 -g -target bpf -I"/usr/include/$(uname -m)-linux-gnu" -c "$source/filter.bpf.c" -o "$work/filter.bpf.o"
g++-14 -std=c++20 -O2 "$source/receive.cc" -o "$work/receive" -lxdp -lbpf

cleanup() {
  ip netns del sl_send 2> /dev/null || true
  ip netns del sl_receive 2> /dev/null || true
}
trap cleanup EXIT
cleanup
ip netns add sl_send
ip netns add sl_receive
ip link add sl_a netns sl_send type veth peer name sl_b netns sl_receive
ip -n sl_send addr add 10.9.0.1/24 dev sl_a
ip -n sl_receive addr add 10.9.0.2/24 dev sl_b
ip -n sl_send link set sl_a up
ip -n sl_receive link set sl_b up

uname -r
ip netns exec sl_receive "$work/receive" sl_b "$work/filter.bpf.o" 1000 > "$work/log" &
receiver=$!
for _ in $(seq 50); do
  grep -q ready "$work/log" && break
  kill -0 "$receiver" 2> /dev/null || break
  sleep 0.1
done
ip netns exec sl_send python3 -c '
import socket, time
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
for i in range(1000):
    s.sendto(b"probe", ("10.9.0.2", 5000))
    time.sleep(0.0001)
'
status=0
wait "$receiver" || status=$?
cat "$work/log"
if ip -n sl_receive link show sl_b | grep -q xdp; then
  echo "the filter is still attached"
  exit 1
fi
exit "$status"
