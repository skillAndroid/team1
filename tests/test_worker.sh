#!/bin/bash
# Tests the worker alone against stub_server. Run from the repository root: tests/test_worker.sh
PORT=5055
pkill -f "stub_server $PORT" 2>/dev/null
rm -f /tmp/w_out.txt /tmp/w_err.txt
(
  sleep 1
  echo "JOB T1-1 10 echo hello"                 # row 2: DONE 0 + output
  sleep 1
  echo "JOB T1-2 10 exit 3"                     # row 3: DONE 3
  sleep 1
  echo "JOB T1-3 10 ls /nonexistent"            # row 3: DONE 2, stderr captured
  sleep 1
  echo "JOB T1-4 2 sleep 100"                   # row 4: KILLED TIMEOUT
  sleep 4
  echo "JOB T1-5 60 sleep 30"                   # row 5: CANCELLED
  sleep 1
  echo "CANCEL T1-5"
  sleep 1
  echo "JOB T1-6 10 kill -9 \$\$"               # killed by somebody else: SIGNAL 9
  sleep 1
  echo "JOB T1-7 60 sleep 30"                   # row 12: SIGTERM -> SIGNAL 9
  sleep 1
  sleep 6
) | ./stub_server $PORT > /tmp/w_out.txt 2>/tmp/w_err.txt &
sleep 0.5
./worker 127.0.0.1 $PORT 1 2>/tmp/w_log.txt &
WPID=$!
sleep 12.5
echo "== processes under worker before SIGTERM (zombies would show Z) =="
ps -o pid,ppid,stat,comm --ppid $WPID
START=$(date +%s.%N)
kill -TERM $WPID
wait $WPID
echo "worker exit code: $?   time to exit: $(echo "$(date +%s.%N) - $START" | bc) s"
echo "== sleep processes left (must be none) =="
pgrep -xf "sleep 30" ; pgrep -xf "sleep 100"
echo "== reports received by the (stub) server =="
cat /tmp/w_out.txt
echo "== worker log =="
cat /tmp/w_log.txt
