#!/usr/bin/env python3
# rfblatency.py — measure damage-to-first-update-byte latency of a VNC
# server. Handshakes RFB 3.8 (SecurityTypes None), keeps an incremental
# FramebufferUpdateRequest pending, then per trial: waits for the frame
# clock to go idle, triggers full-screen damage (xsetroot on the polled
# display), and times until the first FramebufferUpdate byte arrives.
#
#   rfblatency.py <port> <display> [trials]
#
# The xsetroot process-spawn cost (~constant) is inside the measured
# window for every trial, so before/after comparisons of medians isolate
# server-side changes.

import os
import socket
import struct
import subprocess
import sys
import time


def recvn(s, n):
    buf = b""
    while len(buf) < n:
        d = s.recv(n - len(buf))
        if not d:
            raise RuntimeError("connection closed")
        buf += d
    return buf


def drain_until_quiet(s, quiet_s=0.15):
    s.settimeout(quiet_s)
    try:
        while True:
            if not s.recv(1 << 20):
                raise RuntimeError("connection closed")
    except socket.timeout:
        pass


def main():
    port = int(sys.argv[1])
    display = sys.argv[2]
    trials = int(sys.argv[3]) if len(sys.argv) > 3 else 30
    # "small" as 4th arg: damage a 160x120 region via xrefresh instead
    # of the full-screen xsetroot flip (exercises the sub-screen
    # capture path).
    small = len(sys.argv) > 4 and sys.argv[4] in ("small", "mid")

    env = dict(os.environ, DISPLAY=display)

    s = socket.create_connection(("127.0.0.1", port), timeout=10)
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    # Version
    ver = recvn(s, 12)
    assert ver.startswith(b"RFB "), ver
    s.sendall(b"RFB 003.008\n")

    # Security: expect None (1) offered
    (n,) = struct.unpack("!B", recvn(s, 1))
    if n == 0:
        raise RuntimeError("server refused connection")
    types = recvn(s, n)
    assert 1 in types, "SecurityTypes None not offered"
    s.sendall(b"\x01")
    (result,) = struct.unpack("!I", recvn(s, 4))
    assert result == 0, "security handshake failed"

    # ClientInit (shared)
    s.sendall(b"\x01")

    # ServerInit
    w, h = struct.unpack("!HH", recvn(s, 4))
    recvn(s, 16)                      # pixel format
    (namelen,) = struct.unpack("!I", recvn(s, 4))
    recvn(s, namelen)

    # SetEncodings: Raw only (parse-free client)
    s.sendall(struct.pack("!BxH", 2, 1) + struct.pack("!i", 0))

    def fbur():
        s.sendall(struct.pack("!BBHHHH", 3, 1, 0, 0, w, h))

    # Initial full update: request + drain
    s.sendall(struct.pack("!BBHHHH", 3, 0, 0, 0, w, h))
    drain_until_quiet(s, 0.3)

    trigger = None
    if small:
        cmd = [os.environ.get("XDAMAGETRIGGER", "/tmp/xdamagetrigger")]
        cmd += os.environ.get("XDAMAGE_GEOM", "").split()
        trigger = subprocess.Popen(cmd, env=env, stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE)
        assert trigger.stdout.readline().strip() == b"ready"

    lat = []
    colors = ["red", "blue"]
    for t in range(trials):
        fbur()
        # Let the frame clock go fully idle (needs > one frame interval
        # of quiet after the last update).
        time.sleep(0.4)

        t0 = time.perf_counter()
        if small:
            trigger.stdin.write(b"x\n")
            trigger.stdin.flush()
            trigger.stdout.readline()      # draw acked (XSync done)
        else:
            subprocess.run(["xsetroot", "-solid", colors[t % 2]], env=env,
                           check=True)
        s.settimeout(5.0)
        first = s.recv(1)             # first byte of the update
        t1 = time.perf_counter()
        if not first:
            raise RuntimeError("connection closed mid-trial")
        lat.append((t1 - t0) * 1000.0)

        drain_until_quiet(s)

    if trigger:
        trigger.stdin.close()
        trigger.wait()

    lat.sort()
    n = len(lat)
    print("trials=%d median=%.1f ms  p10=%.1f  p90=%.1f  min=%.1f  max=%.1f"
          % (n, lat[n // 2], lat[n // 10], lat[(n * 9) // 10],
             lat[0], lat[-1]))


if __name__ == "__main__":
    main()
