#!/bin/bash
# Makes a network card with several receive queues put the future's feed into queue 0, where AF_XDP reads it:
#   steer_feed.sh INTERFACE FEED_PORT      needs root and a card that can sort packets by port
#   ethtool -L INTERFACE combined 1        for other cards: leaves only one queue
# Also stops the card from taking the tags of VLANs out of packets, because the filter could not tell them apart then.
# "ethtool -n INTERFACE" lists the rules, and "ethtool -N INTERFACE delete NUMBER" removes one.
set -euo pipefail
interface=$1
first_port=$2
ethtool -K "$interface" ntuple on rxvlan off
for port in "$first_port" $((first_port + 1)) $((first_port + 2)); do
  ethtool -N "$interface" flow-type udp4 dst-port "$port" action 0
done
ethtool -n "$interface"
