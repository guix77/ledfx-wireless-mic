#!/bin/bash

# Separate process groups let cleanup reach socat's forked UDP workers too.
set -m

socat_pid=
pacat_pid=
work_dir=

log() {
  printf 'bridge: %s\n' "$*" >&2
}

limit_errors() {
  # -d0 is the primary socat noise control. This additional cap applies BEFORE
  # Docker logging, including in an error storm. It never touches audio data.
  awk -v source="$1" '
    BEGIN { window = systime(); shown = 0; suppressed = 0 }
    {
      now = systime()
      if (now - window >= 60) {
        if (suppressed) {
          printf "bridge: %s: suppressed %d additional error lines\n", source, suppressed
        }
        window = now; shown = 0; suppressed = 0
      }
      if (shown < 5) {
        printf "bridge: %s: %s\n", source, substr($0, 1, 1024)
        shown++
      } else {
        suppressed++
        if (suppressed == 1) {
          printf "bridge: %s: further errors rate-limited for this 60s window\n", source
        }
      }
      fflush()
    }
    END {
      if (suppressed) {
        printf "bridge: %s: suppressed %d additional error lines\n", source, suppressed
      }
    }
  ' >&2
}

cleanup() {
  trap '' TERM INT
  for pid in "$socat_pid" "$pacat_pid"; do
    if [ -n "$pid" ]; then
      kill -TERM -- "-$pid" 2>/dev/null || true
    fi
  done
  # Bound shutdown even if a worker ignores TERM or is blocked on the FIFO.
  sleep 0.2
  for pid in "$socat_pid" "$pacat_pid"; do
    if [ -n "$pid" ]; then
      kill -KILL -- "-$pid" 2>/dev/null || true
      wait "$pid" 2>/dev/null || true
    fi
  done
  if [ -n "$work_dir" ]; then
    rm -rf -- "$work_dir"
  fi
}

trap cleanup EXIT
trap 'exit 0' TERM INT

log 'waiting for PulseAudio'
# A socket file alone does not establish that PulseAudio is accepting clients.
# Stay quiet during an outage and put a timeout on each connection attempt.
until timeout 5 pactl info >/dev/null 2>&1; do
  sleep 2
done

work_dir=$(mktemp -d) || exit 1
mkfifo -m 600 "$work_dir/audio" || exit 1

log 'starting UDP receiver and pacat'
# Keep the deployed transport and audio buffering unchanged. The FIFO is a
# kernel pipe, not an audio file; it allows both child PIDs to be tracked.
socat -d0 UDP-LISTEN:12345,fork STDOUT >"$work_dir/audio" 2> >(limit_errors socat) &
socat_pid=$!
pacat --format=s32le --rate=48000 --channels=1 --latency-msec=50 <"$work_dir/audio" 2> >(limit_errors pacat) &
pacat_pid=$!

# Unlike waiting for a shell pipeline, this returns as soon as EITHER child
# exits, even if socat's listening parent is still alive after pacat dies.
wait -n -p exited_pid "$socat_pid" "$pacat_pid"
status=$?
if [ "${exited_pid:-}" = "$pacat_pid" ]; then
  process=pacat
elif [ "${exited_pid:-}" = "$socat_pid" ]; then
  process=socat
else
  process=child
fi
log "$process exited (status=$status); restarting bridge after 3s"
cleanup
trap - EXIT
trap 'exit 0' TERM INT
sleep 3
# Even a clean child exit is unexpected for this continuous audio stream.
exit 1
