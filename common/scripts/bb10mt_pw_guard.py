#!/usr/bin/env python3
"""Run bb10mt with a pty, answer the bootrom password prompt, and abort if the attempts counter ever drops (wrong password)."""
import os
import pty
import re
import select
import signal
import sys


def main():
    if len(sys.argv) < 3:
        sys.exit("Usage: bb10mt_pw_guard.py <logfile> <cmd> [args...]")
    pw_str = os.environ.get("BB_PASSWORD")
    if pw_str is None:
        pw_str = os.environ.get("PB_PASSWORD", "")
    pw = pw_str.encode() + b"\n"
    log = open(sys.argv[1], "ab")
    pid, fd = pty.fork()
    if pid == 0:
        os.execvp(sys.argv[2], sys.argv[2:])

    def _forward_signal(signum, _frame):
        try:
            os.kill(pid, signum)
        except ProcessLookupError:
            pass

    signal.signal(signal.SIGINT, _forward_signal)
    signal.signal(signal.SIGTERM, _forward_signal)

    buf = b""
    first = None
    aborted = False
    while True:
        try:
            r, _, _ = select.select([fd], [], [], 1)
            if not r:
                continue
            data = os.read(fd, 4096)
        except OSError:
            break
        if not data:
            break
        log.write(data)
        log.flush()
        buf += data
        m = re.search(rb"Enter password \((\d+)/(\d+)\)", buf)
        if m:
            left = int(m.group(1))
            if not pw_str:
                log.write(
                    f"\n!!! device requires a password ({left} tries left) but none was provided, aborting\n".encode()
                )
                log.flush()
                aborted = True
                try:
                    os.kill(pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass
                break
            if first is None:
                first = left
            if left < first:
                log.write(
                    f"\n!!! attempts dropped {first}->{left}: wrong password, aborting\n".encode()
                )
                log.flush()
                aborted = True
                try:
                    os.kill(pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass
                break
            os.write(fd, pw)
            buf = buf[m.end() :]
    try:
        os.close(fd)
    except OSError:
        pass
    _, status = os.waitpid(pid, 0)
    exit_code = os.waitstatus_to_exitcode(status)
    if aborted and exit_code == 0:
        exit_code = 1
    log.write(f"\nEXIT {exit_code}\n".encode())
    log.flush()
    log.close()
    sys.exit(exit_code if exit_code >= 0 else 128 + (-exit_code))


if __name__ == "__main__":
    main()
