#!/usr/bin/env python3
"""rfbrecord.py — record a live RFB session into the files decperf/encperf want.

Acts as a minimal RFB client: connects to a server, performs the handshake,
asks for updates, and writes the server->client stream to disk. Recording from
a purpose-built client rather than proxying a real viewer matters for two
reasons.

First, decperf cannot cope with a framebuffer resize — its CConn does not
override CConnection::resizeFramebuffer(), whose base implementation is
assert(false). A stock viewer advertises the DesktopSize and
ExtendedDesktopSize pseudo-encodings, the server then sends a desktop-size
rect, and replaying that capture aborts. This client requests only real
encodings, so no resize ever enters the stream.

Second, it needs no X display, so a capture can be recorded headless.

The perf tools each resume a CConnection partway through, so each needs the
stream cut at a different point. Both cuts come from one recording:

  decperf   setState(RFBSTATE_INITIALISATION)  -> from ServerInit onwards
  encperf   setState(RFBSTATE_NORMAL)          -> after ServerInit, plus
                                                  -width/-height/-format

Only RFB 3.8 with SecurityTypes None is supported; anything else is rejected
rather than silently mis-recorded.
"""

import argparse
import select
import socket
import struct
import sys
import time

# Real encodings only. Deliberately no DesktopSize (-223) or
# ExtendedDesktopSize (-308): see the module docstring.
ENCODINGS = [
    7,   # Tight
    16,  # ZRLE
    5,   # Hextile
    2,   # RRE
    1,   # CopyRect
    0,   # Raw
]


def recv_exact(sock, n):
    buf = b""
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError(f"connection closed after {len(buf)} of {n} bytes")
        buf += chunk
    return buf


def format_name(pf):
    """Map a ServerInit pixel format to a name PixelFormat::parse() accepts."""
    bpp, depth, big, true = pf[0], pf[1], pf[2], pf[3]
    rmax, gmax, bmax = struct.unpack(">HHH", pf[4:10])
    rsh, gsh, bsh = pf[10], pf[11], pf[12]
    if not true:
        return None
    if (rmax, gmax, bmax) == (255, 255, 255):
        if (rsh, gsh, bsh) == (16, 8, 0):
            return "rgb888"
        if (rsh, gsh, bsh) == (0, 8, 16):
            return "bgr888"
    if (rmax, gmax, bmax) == (31, 63, 31):
        if (rsh, gsh, bsh) == (11, 5, 0):
            return "rgb565"
        if (rsh, gsh, bsh) == (0, 5, 11):
            return "bgr565"
    return None


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, required=True)
    ap.add_argument("--out", required=True,
                    help="capture for decperf (from ServerInit)")
    ap.add_argument("--out-normal",
                    help="capture for encperf (after ServerInit)")
    ap.add_argument("--secs", type=float, default=10.0,
                    help="how long to keep requesting updates")
    args = ap.parse_args()

    sock = socket.create_connection((args.host, args.port), timeout=10)

    # ── Handshake ───────────────────────────────────────────────────────────
    version = recv_exact(sock, 12)
    if version != b"RFB 003.008\n":
        print(f"[rfbrecord] ERROR: need RFB 3.8, server offered {version!r}",
              file=sys.stderr)
        return 1
    sock.sendall(b"RFB 003.008\n")

    n = recv_exact(sock, 1)[0]
    if n == 0:
        reason_len = struct.unpack(">I", recv_exact(sock, 4))[0]
        reason = recv_exact(sock, reason_len).decode("utf-8", "replace")
        print(f"[rfbrecord] ERROR: server refused connection: {reason}",
              file=sys.stderr)
        return 1
    types = set(recv_exact(sock, n))
    if 1 not in types:
        print(f"[rfbrecord] ERROR: server offers no None security type "
              f"(got {sorted(types)}) — start it with -SecurityTypes None",
              file=sys.stderr)
        return 1
    sock.sendall(bytes([1]))                      # choose None

    result = struct.unpack(">I", recv_exact(sock, 4))[0]
    if result != 0:
        print(f"[rfbrecord] ERROR: security handshake failed ({result})",
              file=sys.stderr)
        return 1

    sock.sendall(bytes([1]))                      # ClientInit, shared

    # ── ServerInit — the first cut point ────────────────────────────────────
    head = recv_exact(sock, 24)
    width, height = struct.unpack(">HH", head[0:4])
    pf = head[4:20]
    namelen = struct.unpack(">I", head[20:24])[0]
    name = recv_exact(sock, namelen)
    serverinit = head + name

    fmt = format_name(pf)
    print(f"[rfbrecord] connected: {width}x{height}, {pf[0]}bpp depth {pf[1]}"
          f"{', ' + fmt if fmt else ''} — desktop {name.decode('utf-8','replace')!r}",
          flush=True)

    init_f = open(args.out, "wb")
    init_f.write(serverinit)                      # decperf replays ServerInit
    normal_f = open(args.out_normal, "wb") if args.out_normal else None

    def record(data):
        init_f.write(data)
        if normal_f:
            normal_f.write(data)

    # ── Ask for updates ─────────────────────────────────────────────────────
    msg = struct.pack(">BBH", 2, 0, len(ENCODINGS))
    msg += b"".join(struct.pack(">i", e) for e in ENCODINGS)
    sock.sendall(msg)

    # Full update first, then incremental for the rest of the session.
    sock.sendall(struct.pack(">BBHHHH", 3, 0, 0, 0, width, height))

    deadline = time.monotonic() + args.secs
    last_request = 0.0
    total = 0
    sock.setblocking(False)
    while time.monotonic() < deadline:
        r, _, _ = select.select([sock], [], [], 0.05)
        if r:
            try:
                data = sock.recv(65536)
            except (BlockingIOError, InterruptedError):
                continue
            if not data:
                print("[rfbrecord] server closed the connection", flush=True)
                break
            record(data)
            total += len(data)
        now = time.monotonic()
        if now - last_request >= 0.05:
            try:
                sock.sendall(struct.pack(">BBHHHH", 3, 1, 0, 0, width, height))
            except OSError:
                break
            last_request = now

    init_f.close()
    if normal_f:
        normal_f.close()
    try:
        sock.close()
    except OSError:
        pass

    if total == 0:
        print("[rfbrecord] ERROR: no framebuffer data received",
              file=sys.stderr)
        return 1

    print(f"[rfbrecord] recorded {total} bytes of updates", flush=True)
    if fmt:
        encargs = f"-width {width} -height {height} -format {fmt}"
        print(f"[rfbrecord] encperf args: {encargs}", flush=True)
        # Sidecar so callers need not re-derive the geometry: encperf resumes
        # at RFBSTATE_NORMAL and so never sees the ServerInit that carries it.
        with open(args.out + ".encargs", "w") as f:
            f.write(encargs + "\n")
    else:
        print("[rfbrecord] WARNING: unrecognised pixel format; pass encperf "
              "an explicit -format", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
