#!/bin/sh
# Called by ifwatchd when rndis0/ecm0/ncm0 goes down or departs.
# Stops only the sshd listener process so the next USB plug binds cleanly.

for p in $(pidin -F "%a %A" 2>/dev/null | awk '$2 == "/usr/sbin/sshd" && NF == 2 {print $1}'); do
    kill "$p" 2>/dev/null
done
