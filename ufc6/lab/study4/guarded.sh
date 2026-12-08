#!/bin/sh
# guarded.sh <log> <command...>: waits until the game is closed, runs the command, kills it (and its
# children) as soon as the game starts, then waits and retries. Exit status: the command's.
log=$1; shift
while :; do
  until ! tasklist | grep -qi kyty_emulator; do sleep 60; done
  "$@" > "$log" 2>&1 &
  pid=$!
  winpid=$(cat /proc/$pid/winpid)
  aborted=0
  while kill -0 $pid 2>/dev/null; do
    if tasklist | grep -qi kyty_emulator-merge; then
      taskkill //F //T //PID $winpid >/dev/null 2>&1; kill $pid 2>/dev/null; aborted=1; break
    fi
    sleep 2
  done
  if [ $aborted = 1 ]; then echo "aborted (game started), waiting" >> "$log.retries"; continue; fi
  wait $pid; rc=$?
  echo "exit $rc"; exit $rc
done
