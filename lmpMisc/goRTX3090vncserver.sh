#!/bin/bash
# goRTX3090vncserver.sh — Start the TigerVNC custom Xvnc on a free (or specified) X display
#
# Usage:
#   ./goRTX3090vncserver.sh               # auto-find first free :N display, start server
#   ./goRTX3090vncserver.sh :N            # use display :N (error if already in use)
#   ./goRTX3090vncserver.sh --kill :N     # kill display :N and all its processes
#   ./goRTX3090vncserver.sh --plasma      # KDE Plasma desktop (default)
#   ./goRTX3090vncserver.sh --openbox     # openbox + xterm instead of Plasma
#
# Options can be combined:
#   ./goRTX3090vncserver.sh :8 --openbox
#   ./goRTX3090vncserver.sh --kill :6

set -euo pipefail

. "$(dirname "$(readlink -f "$0")")/common.sh"

CUSTOM_XVNC="$XVNC_BIN"
USE_PLASMA=1
REQUESTED_DISP=""
KILL_MODE=0
DISP_SCAN_START=1

# ─── argument parsing ────────────────────────────────────────────────────────
while [[ $# -gt 0 ]]; do
  case "$1" in
    --plasma)  USE_PLASMA=1; shift ;;
    --openbox) USE_PLASMA=0; shift ;;
    --kill)
      KILL_MODE=1
      shift
      if [[ $# -gt 0 && "$1" =~ ^:[0-9]+$ ]]; then
        REQUESTED_DISP="$1"; shift
      else
        echo "ERROR: --kill requires a display argument, e.g.  --kill :6" >&2
        exit 1
      fi
      ;;
    :*)
      if [[ "$1" =~ ^:[0-9]+$ ]]; then
        REQUESTED_DISP="$1"; shift
      else
        echo "ERROR: invalid display '$1' — expected :N (e.g. :6)" >&2
        exit 1
      fi
      ;;
    -h|--help)
      sed -n '2,13p' "$0" | sed 's/^# \?//'
      exit 0
      ;;
    *)
      echo "ERROR: unknown argument '$1'" >&2
      echo "Usage: $0 [--plasma|--openbox] [--kill] [:N]" >&2
      exit 1
      ;;
  esac
done

# ─── helpers ─────────────────────────────────────────────────────────────────

# Returns 0 if TCP port $1 has a listener, 1 if it is free.
# Avoids ss filter expressions (unreliable on older iproute2 — ignoring an
# unrecognised filter dumps ALL sockets and makes every port look occupied).
_port_is_listening() {
  local port="$1"
  # ss: local-address field is col 5 with Netid header, col 4 without.
  # Split the last colon-separated token and compare numerically.
  if ss -tln 2>/dev/null | awk -v p="${port}" '
      NR==1 { col = ($1=="Netid") ? 5 : 4; next }
      { n = split($col, a, ":"); if (a[n]+0 == p+0) { exit 0 } }
      END { exit 1 }'; then
    return 0
  fi
  # Fallback: netstat (net-tools)
  if command -v netstat >/dev/null 2>&1; then
    netstat -tln 2>/dev/null | awk -v p="${port}" '
      NR<=2 { next }
      { n = split($4, a, ":"); if (a[n]+0 == p+0) { exit 0 } }
      END { exit 1 }' && return 0
  fi
  return 1
}

# Print the PID listening on TCP port $1, or empty string.
_port_listener_pid() {
  local port="$1"
  local pid=""
  # ss -tlnp includes users:(("name",pid=N,fd=M))
  if command -v ss >/dev/null 2>&1; then
    pid=$(ss -tlnp 2>/dev/null | awk -v p="${port}" '
        NR==1 { col = ($1=="Netid") ? 5 : 4; next }
        { n = split($col, a, ":"); if (a[n]+0 == p+0) { print $0; exit } }
      ' | grep -oP 'pid=\K[0-9]+' | head -1)
  fi
  echo "$pid"
}

# Returns 0 if display :N appears free, 1 if it is in use.
disp_is_free() {
  local n="$1"
  local lock="/tmp/.X${n}-lock"
  local sock="/tmp/.X11-unix/X${n}"
  local port=$((5900 + n))

  # Lock file present → occupied (even a stale one; use --kill to reclaim)
  [[ -e "$lock" ]] && return 1

  # Unix socket present → occupied
  [[ -e "$sock" ]] && return 1

  # rfb port already bound?
  _port_is_listening "$port" && return 1

  return 0
}

# Print a human-readable reason why display :N is occupied.
disp_why_busy() {
  local n="$1"
  local lock="/tmp/.X${n}-lock"
  local sock="/tmp/.X11-unix/X${n}"
  local port=$((5900 + n))

  if [[ -e "$lock" ]]; then
    local lpid
    lpid=$(< "$lock" tr -d '[:space:]' 2>/dev/null) || lpid="?"
    if [[ "$lpid" =~ ^[0-9]+$ ]] && kill -0 "$lpid" 2>/dev/null; then
      local comm
      comm=$(ps -p "$lpid" -o comm= 2>/dev/null || echo "?")
      echo "lock file $lock is held by PID $lpid ($comm)"
    else
      echo "stale lock file $lock exists (PID $lpid is not running — use --kill :${n} to clean up)"
    fi
    return
  fi

  if [[ -e "$sock" ]]; then
    echo "Unix socket $sock already exists"
    return
  fi

  if _port_is_listening "$port"; then
    local holder
    holder=$(_port_listener_pid "$port")
    if [[ -n "$holder" ]]; then
      local comm
      comm=$(ps -p "$holder" -o comm= 2>/dev/null || echo "?")
      echo "rfb port ${port} is already bound by PID $holder ($comm)"
    else
      echo "rfb port ${port} is already bound"
    fi
    return
  fi
}

# Print the first free display number in [DISP_SCAN_START, 99], or exit 1.
find_free_display() {
  local n
  for n in $(seq "$DISP_SCAN_START" 99); do
    if disp_is_free "$n"; then
      echo "$n"
      return 0
    fi
  done
  echo "ERROR: no free X display found in :${DISP_SCAN_START}–:99" >&2
  return 1
}

# Send SIGTERM (then SIGKILL after a grace period) to a list of PIDs.
# Usage: _term_then_kill grace_seconds pid [pid ...]
_term_then_kill() {
  local grace="$1"; shift
  local pids=("$@")
  local alive=()

  for pid in "${pids[@]}"; do
    [[ "$pid" =~ ^[0-9]+$ ]] || continue
    kill -0 "$pid" 2>/dev/null || continue
    local comm
    comm=$(ps -p "$pid" -o comm= 2>/dev/null || echo "?")
    echo "    SIGTERM → PID ${pid} (${comm})"
    kill -TERM "$pid" 2>/dev/null || true
    alive+=("$pid")
  done

  [[ ${#alive[@]} -eq 0 ]] && return

  sleep "$grace"

  for pid in "${alive[@]}"; do
    kill -0 "$pid" 2>/dev/null || continue
    local comm
    comm=$(ps -p "$pid" -o comm= 2>/dev/null || echo "?")
    echo "    SIGKILL → PID ${pid} (${comm}) (did not exit)"
    kill -KILL "$pid" 2>/dev/null || true
  done
}

# Collect PIDs of all processes that have the X socket open or carry DISPLAY=:N
# in their environment.  Results printed one per line.
collect_display_clients() {
  local n="$1"
  local sock="/tmp/.X11-unix/X${n}"
  local seen=()

  # lsof on the socket — most direct method
  if command -v lsof >/dev/null 2>&1 && [[ -e "$sock" ]]; then
    while read -r pid; do
      [[ "$pid" =~ ^[0-9]+$ ]] && seen+=("$pid")
    done < <(lsof -t "$sock" 2>/dev/null | sort -u)
  fi

  # Scan /proc/*/environ for DISPLAY=:N (catches processes started with that
  # display even if they open no socket, and works when lsof is absent).
  for envfile in /proc/[0-9]*/environ; do
    [[ -f "$envfile" ]] || continue
    local pid="${envfile#/proc/}"
    pid="${pid%%/*}"
    [[ "$pid" =~ ^[0-9]+$ ]] || continue
    # Exact match: NUL-separated env vars, so convert and grep whole line
    if tr '\0' '\n' < "$envfile" 2>/dev/null | grep -qx "DISPLAY=:${n}"; then
      seen+=("$pid")
    fi
  done

  # Deduplicate and print
  printf '%s\n' "${seen[@]}" | sort -u
}

# ─── kill mode ───────────────────────────────────────────────────────────────
if [[ "$KILL_MODE" -eq 1 ]]; then
  n="${REQUESTED_DISP#:}"
  lock="/tmp/.X${n}-lock"
  sock="/tmp/.X11-unix/X${n}"
  rfb_port=$((5900 + n))

  # Sanity-check: is there actually anything to kill?
  if [[ ! -f "$lock" && ! -e "$sock" ]] && ! _port_is_listening "$rfb_port"; then
    echo "INFO: display :${n} does not appear to be running (no lock, socket, or rfb port)."
    exit 0
  fi

  echo "==> Killing display :${n}  (rfb port ${rfb_port}) ..."

  # Get X server PID from lock file (before killing clients that might remove it)
  xpid=""
  if [[ -f "$lock" ]]; then
    xpid=$(< "$lock" tr -d '[:space:]' 2>/dev/null) || xpid=""
    [[ "$xpid" =~ ^[0-9]+$ ]] || xpid=""
  fi

  # Step 1: Kill display clients (everything that isn't the X server itself)
  mapfile -t client_pids < <(collect_display_clients "$n")

  # Remove the X server PID from the client list so we kill it last
  filtered_clients=()
  for pid in "${client_pids[@]}"; do
    [[ -n "$xpid" && "$pid" == "$xpid" ]] && continue
    filtered_clients+=("$pid")
  done

  if [[ ${#filtered_clients[@]} -gt 0 ]]; then
    echo "    Stopping ${#filtered_clients[@]} client process(es) ..."
    _term_then_kill 2 "${filtered_clients[@]}"
  fi

  # Step 2: Kill the X server
  if [[ -n "$xpid" ]] && kill -0 "$xpid" 2>/dev/null; then
    echo "    Stopping X server PID ${xpid} ..."
    kill -TERM "$xpid" 2>/dev/null || true
    for _ in $(seq 1 15); do
      kill -0 "$xpid" 2>/dev/null || break
      sleep 0.2
    done
    kill -KILL "$xpid" 2>/dev/null || true
  fi

  # Belt-and-suspenders: pkill by name for our custom Xvnc on this display
  pkill -u "$(id -un)" -f "tiger.*Xvnc.*:${n}\b" 2>/dev/null || true
  pkill -u "$(id -un)" -f "Xvnc.*:${n}\b"         2>/dev/null || true

  # Step 3: Release the rfb port if something still holds it
  if command -v fuser >/dev/null 2>&1; then
    fuser -k "${rfb_port}/tcp" 2>/dev/null || true
  fi

  sleep 0.3

  # Step 4: Remove stale lock and socket
  rm -f "$lock" "$sock" 2>/dev/null || true

  echo "    Display :${n} killed and cleaned up."
  exit 0
fi

# ─── resolve target display ──────────────────────────────────────────────────
if [[ -n "$REQUESTED_DISP" ]]; then
  DISP_NUM="${REQUESTED_DISP#:}"
  if ! disp_is_free "$DISP_NUM"; then
    echo "ERROR: display :${DISP_NUM} is already in use." >&2
    echo "       Reason: $(disp_why_busy "$DISP_NUM")" >&2
    echo "       Run:  $0 --kill :${DISP_NUM}  to release it first." >&2
    exit 1
  fi
else
  DISP_NUM=$(find_free_display)
fi

DISP=":${DISP_NUM}"
RFB_PORT=$((5900 + DISP_NUM))
mkdir -p "$HOME/.vnc"
XVNC_LOG="$HOME/.vnc/xvnc${DISP_NUM}.log"
PLASMA_LOG="$HOME/.vnc/plasma${DISP_NUM}.log"

echo "==> Using display ${DISP}  (rfb port ${RFB_PORT})"

# ─── prerequisite check ──────────────────────────────────────────────────────
missing=()
if [[ "$USE_PLASMA" -eq 1 ]]; then
  command -v startplasma-x11 >/dev/null 2>&1 || missing+=(plasma-workspace)
else
  command -v openbox >/dev/null 2>&1 || missing+=(openbox)
  command -v xterm   >/dev/null 2>&1 || missing+=(xterm)
fi

if [[ ${#missing[@]} -gt 0 ]]; then
  echo "ERROR: missing packages: ${missing[*]}" >&2
  echo "       sudo dnf install -y ${missing[*]}" >&2
  exit 1
fi

if [[ ! -x "$CUSTOM_XVNC" ]]; then
  echo "ERROR: custom Xvnc not found at $CUSTOM_XVNC" >&2
  echo "       Run the Xvnc autotools build in ~/build-tigervnc/unix/xserver" >&2
  exit 1
fi

# ─── start Xvnc ──────────────────────────────────────────────────────────────
echo "==> Starting custom Xvnc ${DISP} (port ${RFB_PORT}) ..."
nohup "$CUSTOM_XVNC" "$DISP" \
  -rfbport "$RFB_PORT" \
  -SecurityTypes None \
  -geometry 1680x1050 -depth 24 \
  -fp built-ins \
  -EncodeThreads 6 \
  </dev/null >"$XVNC_LOG" 2>&1 &
XVNC_PID=$!

# Wait for the Unix socket (up to 10 s), detecting early crashes immediately.
echo -n "    Waiting for ${DISP} socket ..."
XVNC_CRASHED=0
for i in $(seq 1 20); do
  [[ -S "/tmp/.X11-unix/X${DISP_NUM}" ]] && break
  if ! kill -0 "$XVNC_PID" 2>/dev/null; then
    XVNC_CRASHED=1
    break
  fi
  sleep 0.5
  echo -n "."
done
echo ""

if [[ "$XVNC_CRASHED" -eq 1 ]]; then
  echo "ERROR: Xvnc ${DISP} exited immediately (PID ${XVNC_PID})" >&2
  echo "       command: $CUSTOM_XVNC $DISP -rfbport $RFB_PORT -SecurityTypes None ..." >&2
  echo "--- $XVNC_LOG ---" >&2
  cat "$XVNC_LOG" >&2
  exit 1
fi

if [[ ! -S "/tmp/.X11-unix/X${DISP_NUM}" ]]; then
  echo "ERROR: Xvnc ${DISP} did not create its socket within 10 s (PID ${XVNC_PID} still running)" >&2
  echo "       command: $CUSTOM_XVNC $DISP -rfbport $RFB_PORT -SecurityTypes None ..." >&2
  echo "--- $XVNC_LOG ---" >&2
  cat "$XVNC_LOG" >&2
  exit 1
fi
echo "    Xvnc ${DISP} ready  (PID ${XVNC_PID})"

# ─── start desktop ───────────────────────────────────────────────────────────
if [[ "$USE_PLASMA" -eq 1 ]]; then
  echo "==> Starting KDE Plasma on ${DISP} ..."
  DISPLAY=$DISP nohup startplasma-x11 </dev/null >"$PLASMA_LOG" 2>&1 &
  PLASMA_PID=$!

  echo -n "    Waiting for kwin_x11 ..."
  PLASMA_CRASHED=0
  for i in $(seq 1 30); do
    pgrep -u "$(id -un)" kwin_x11 >/dev/null 2>&1 && break
    if ! kill -0 "$PLASMA_PID" 2>/dev/null; then
      PLASMA_CRASHED=1
      break
    fi
    sleep 1
    echo -n "."
  done
  echo ""

  if [[ "$PLASMA_CRASHED" -eq 1 ]]; then
    echo "ERROR: startplasma-x11 exited early (PID ${PLASMA_PID})" >&2
    echo "--- $PLASMA_LOG ---" >&2
    cat "$PLASMA_LOG" >&2
    exit 1
  fi

  if ! pgrep -u "$(id -un)" kwin_x11 >/dev/null 2>&1; then
    echo "ERROR: kwin_x11 did not appear within 30 s (startplasma-x11 PID ${PLASMA_PID} still running)" >&2
    echo "--- $PLASMA_LOG ---" >&2
    cat "$PLASMA_LOG" >&2
    exit 1
  fi
  echo "    KDE Plasma ready"
  DESKTOP_LABEL="KDE Plasma"
else
  echo "==> Starting openbox + xterm on ${DISP} ..."
  DISPLAY=$DISP nohup openbox </dev/null >/dev/null 2>&1 &
  sleep 0.5
  DISPLAY=$DISP nohup xterm   </dev/null >/dev/null 2>&1 &
  sleep 0.3
  DESKTOP_LABEL="openbox + xterm"
fi

# ─── summary ─────────────────────────────────────────────────────────────────
echo ""
echo "===================================================="
echo " TigerVNC test environment ready on $(hostname)"
echo " Display : ${DISP}    rfb port : ${RFB_PORT}"
echo " Desktop : ${DESKTOP_LABEL}"
echo "===================================================="
echo ""
echo "  Connect:  vncviewer $(hostname):${RFB_PORT}"
echo ""
echo "  Logs:"
echo "    tail -f ${XVNC_LOG}    (Xvnc)"
if [[ "$USE_PLASMA" -eq 1 ]]; then
  echo "    tail -f ${PLASMA_LOG}  (KDE Plasma)"
fi
echo ""
echo "  Stop:     $0 --kill ${DISP}"
echo "===================================================="
