#!/bin/sh
# Run ON the robot (ssh root@<ip>, pw Bv2018) to confirm the local interfaces
# and reveal the command channel the bridge must speak.  Read-only + one map
# request; safe to run while the robot is operating.
#
#   sh probe.sh
echo "== 1. listening TCP ports (looking for 1234 and any control port) =="
netstat -ltn 2>/dev/null || ss -ltn 2>/dev/null

echo; echo "== 2. bvrobot map server (port 1234) =="
if command -v nc >/dev/null; then
    printf 'map' | nc -w 3 127.0.0.1 1234 | head -c 256 | od -An -tx1 | head
else
    echo "(nc not present; bridge --probe will do this instead)"
fi

echo; echo "== 3. state file =="
ls -l /mnt/UDISK/data/state.pbstream /mnt/UDISK/data/state_bak.pbstream 2>/dev/null

echo; echo "== 4. tyclient DP log (last 30 dp lines) =="
grep -aE 'dps|DP ' /mnt/UDISK/bvlog/TYsdk.log 2>/dev/null | tail -30
echo; echo "== DP/command framing (tyclient recv + bvrobot state) =="
grep -aE 'Recv cmd|kBV_RobotState|kSet_' /mnt/UDISK/bvlog/TYclient.log /mnt/UDISK/bvlog/bvrobot.log 2>/dev/null | tail -30

echo; echo "== 5. /etc/bv config =="
ls -l /etc/bv/ 2>/dev/null; cat /etc/bv/version.cfg 2>/dev/null

echo; echo "== 6. running processes =="
ps w 2>/dev/null | grep -E 'bvrobot|tyclient|ygclient' | grep -v grep

echo; echo "== 7. python available? =="
command -v python3 && python3 --version || echo "NO python3 (bridge must be C/shell)"

echo; echo "== 8. shm/MsgQ channel hint (strace tyclient, 3s) =="
if command -v strace >/dev/null; then
    pid=$(pgrep tyclient | head -1)
    [ -n "$pid" ] && timeout 3 strace -f -e trace=write,sendto -p "$pid" 2>&1 | head -40
else
    echo "(strace not present)"
fi

echo; echo "Done. Feed sections 4 and 8 back to fill BvBackend.send_command()."