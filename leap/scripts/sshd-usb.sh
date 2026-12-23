#!/bin/sh
# Started by ifwatchd when rndis0/ecm0/ncm0 comes up (or called directly by afterlife-v4-init).
# Starts sshd bound to the configured USB address (/var/rootdata/usb.ip, default 169.254.0.1).

[ -e /var/rootdata/use.sshd ] || [ -e /var/rootdata/use.usb-sshd ] || exit 0

USB_IP="169.254.0.1"
if [ -r /var/rootdata/usb.ip ]; then
    _uip=$(sed -n '1s/[[:space:]]//g;1p' /var/rootdata/usb.ip 2>/dev/null)
    [ -n "$_uip" ] && USB_IP="$_uip"
fi

if ! ifconfig -a 2>/dev/null | grep -q "inet ${USB_IP} "; then
    exit 0
fi

# Start listener only if not already running (never kill active sshd -R sessions)
if [ -z "$(pidin -F "%a %A" 2>/dev/null | awk '$2 == "/usr/sbin/sshd" && NF == 2 {print $1}')" ]; then
    /usr/sbin/sshd >/dev/null 2>&1
fi
