#!/bin/sh
# Started by ifwatchd when rndis0/ecm0/ncm0 comes up (or called directly by afterlife-v4-init).
# Starts sshd bound to 169.254.0.1 only when that USB address is configured.

[ -e /var/rootdata/use.sshd ] || [ -e /var/rootdata/use.usb-sshd ] || exit 0

if ! ifconfig -a 2>/dev/null | grep -q "inet 169\.254\.0\.1 "; then
    exit 0
fi

# Start listener only if not already running (never kill active sshd -R sessions)
if [ -z "$(pidin -F "%a %A" 2>/dev/null | awk '$2 == "/usr/sbin/sshd" && NF == 2 {print $1}')" ]; then
    /usr/sbin/sshd >/dev/null 2>&1
fi
