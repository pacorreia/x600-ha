#!/usr/bin/env python3
"""
X600 (Neatsvor / "BV" board) -> Home Assistant MQTT bridge.

Runs ON the robot, alongside the stock `tyclient` (so the Tuya app keeps
working). It does two things:

  1. STATE  : reads robot state from local sources and publishes it to MQTT
              (battery, mode, state, error, water, plus the map/trajectory
              stream from bvrobot's TCP-1234 server).
  2. CONTROL: receives commands on MQTT and forwards them to bvrobot.

Why a bridge at all?
  The stock control path is  phone -> Tuya cloud -> tyclient -> (shm IPC) ->
  bvrobot.  There is no LAN control API; bvrobot's only local network surface
  is a map/trajectory dump server on TCP port 1234.  So to control from Home
  Assistant we mirror tyclient's role with a small local daemon.

Confirmed facts baked in (see ../README.md):
  - bvrobot TCP server: port 1234, send "map" -> replies trajectory + global map.
  - state file:        /state.pbstream
  - tyclient log:      /mnt/UDISK/bvlog/TYsdk.log   (DP traffic, useful to tail)
  - UART1 = LiDAR, UART2 = chassis MCU (cleaner_port_number=2)
  - control cmds are BASE_ENUM::dev_ctr_cmd_enum, translated by bvrobot.

The one part that MUST be confirmed on the real robot is the exact command
framing the shm/MsgQ channel expects.  Run `./probe.sh` on the robot; the
command transport is deliberately isolated in `BvBackend.send_command()` so you
can point it at the confirmed channel without touching the rest.

Deps:  pip install paho-mqtt   (or run --probe to just inspect without MQTT)
Usage: x600_bridge.py --host <mqtt-broker> [--probe] [--state-interval 5]
"""

import argparse
import json
import os
import socket
import subprocess
import sys
import time

# ---------------------------------------------------------------- config ----
MAP_PORT         = 1234                    # bvrobot map/trajectory server
STATE_FILE       = "/state.pbstream"       # bvrobot persisted state
TYCLIENT_LOG     = "/mnt/UDISK/bvlog/TYsdk.log"
DISCOVERY_PREFIX = "homeassistant"
NODE_ID          = "x600"
CMD_HELPER       = "/usr/ty/x600_cmd"      # optional tiny C shim on the robot

# Tuya DP ids for this product (productKey zcpce4xrxhx4ep05). Standard sweeper
# DPs; confirm against TYsdk.log with probe.sh before trusting the mapping.
DP = {
    "state": 1, "battery": 2, "fan": 3, "water": 4, "mode": 5,
    "dock": 8, "spot": 9, "edge": 10, "error": 14,
}

# MQTT command topic -> bvrobot command name
COMMANDS = {
    "start": "start", "pause": "pause", "stop": "stop",
    "dock": "dock", "spot": "spot", "edge": "edge", "auto": "auto",
    "set_fan": "set_fan", "set_water": "set_water", "set_mode": "set_mode",
}


def debug(msg):
    sys.stderr.write("[x600] %s\n" % msg)


# ---------------------------------------------------------------- backend ---
class BvBackend:
    """Talks to bvrobot. State reads are confirmed; command framing is the
    single spot to adjust once probe.sh reveals the real channel."""

    def __init__(self, cmd_transport=None):
        self.cmd_transport = cmd_transport   # callable(bytes)->None or None

    # --- state -------------------------------------------------------------
    def read_map(self, timeout=3.0):
        """Send 'map' to the TCP-1234 server, return raw reply."""
        try:
            s = socket.create_connection(("127.0.0.1", MAP_PORT), timeout=timeout)
            s.sendall(b"map")
            s.settimeout(timeout)
            buf = b""
            while len(buf) < (1 << 20):
                chunk = s.recv(4096)
                if not chunk:
                    break
                buf += chunk
            s.close()
            return buf
        except OSError as e:
            debug("map read failed: %s" % e)
            return b""

    def read_state_file(self):
        try:
            with open(STATE_FILE, "rb") as f:
                return f.read()
        except OSError:
            return b""

    def tail_dps(self, since=0):
        """Return (matching_lines, new_offset) from the tyclient log."""
        out, off = [], since
        try:
            with open(TYCLIENT_LOG, "r", errors="replace") as f:
                f.seek(since)
                for line in f:
                    off = f.tell()
                    if "dps" in line or "DP " in line or "DP:" in line:
                        out.append(line.rstrip())
        except OSError:
            pass
        return out, off

    # --- control -----------------------------------------------------------
    def send_command(self, name, arg=None):
        """Forward a command to bvrobot.

        TODO(confirm-on-device): replace with the real shm/MsgQ frame for
        dev_ctr_cmd_enum. Until then: use an injected transport, else a helper
        binary if present, else log. probe.sh / README explain how to fill in.
        """
        if self.cmd_transport:
            self.cmd_transport(json.dumps({"cmd": name, "arg": arg}).encode())
            return True
        if os.path.exists(CMD_HELPER):
            try:
                subprocess.run([CMD_HELPER, name] +
                               ([str(arg)] if arg is not None else []),
                               check=False, timeout=5)
                return True
            except Exception as e:
                debug("cmd helper failed: %s" % e)
        debug("cmd %s(%s) NOT delivered (no transport configured)" % (name, arg))
        return False


# ---------------------------------------------------------------- mqtt ------
class Mqtt:
    """paho wrapper; degrades to print-only if paho-mqtt is absent."""

    def __init__(self, host, port, user, pw, client_id):
        self.cli = None
        self.online = False
        try:
            import paho.mqtt.client as mqtt
        except ImportError:
            debug("paho-mqtt not installed; print-only mode")
            return
        self.cli = mqtt.Client(client_id=client_id, clean_session=True)
        if user:
            self.cli.username_pw_set(user, pw or "")
        self._host, self._port = host, port
        self._on_message = None

    def start(self):
        if not self.cli:
            return
        self.cli.on_message = self._dispatch
        try:
            self.cli.connect(self._host, self._port, keepalive=60)
            self.cli.loop_start()
            self.online = True
        except Exception as e:
            debug("mqtt connect failed: %s" % e)

    def _dispatch(self, client, _userdata, msg):
        if self._on_message:
            self._on_message(msg.topic, msg.payload)

    def on_message(self, fn):
        self._on_message = fn

    def publish(self, topic, payload, retain=False):
        if self.cli and self.online:
            self.cli.publish(topic, payload, retain=retain)
        else:
            debug("pub %s <- %s" % (topic, payload))

    def publish_json(self, topic, obj, retain=False):
        self.publish(topic, json.dumps(obj), retain)


# ---------------------------------------------------------------- bridge ----
class Bridge:
    def __init__(self, mqtt, backend, state_interval):
        self.mqtt = mqtt
        self.backend = backend
        self.state_interval = state_interval
        self.log_off = 0
        self.base = "x600_bridge/%s" % NODE_ID

    def topic(self, sub):
        return "%s/%s" % (self.base, sub)

    # --- discovery ---------------------------------------------------------
    def publish_discovery(self):
        d = DISCOVERY_PREFIX
        vac = {
            "~": self.base,
            "name": "X600 Vacuum",
            "unique_id": NODE_ID,
            "stat_t": self.topic("state"),
            "cmd_t": self.topic("cmd"),
            "bat_t": self.topic("battery"),
            "mode_cmd_t": self.topic("set_mode"),
            "fan_cmd_t": self.topic("set_fan"),
            "fan_spd_t": self.topic("fan"),
            "preset_modes": ["quiet", "balanced", "max", "speed"],
        }
        self.mqtt.publish_json("%s/vacuum/%s/config" % (d, NODE_ID), vac, retain=True)
        for key, dev in (("battery", "Battery"), ("fan", "Fan"), ("state", "State"),
                         ("error", "Error"), ("water", "Water")):
            self.mqtt.publish_json(
                "%s/sensor/%s_%s/config" % (d, NODE_ID, key),
                {"name": "X600 %s" % dev, "unique_id": "%s_%s" % (NODE_ID, key),
                 "stat_t": self.topic(key)}, retain=True)

    # --- loops -------------------------------------------------------------
    def on_command(self, topic, payload):
        if not topic.endswith("/cmd"):
            return
        name = payload.decode(errors="replace").strip()
        arg = None
        if ":" in name:
            name, arg = name.split(":", 1)
        ok = self.backend.send_command(name, arg)
        self.mqtt.publish(self.topic("cmd_resp"),
                          json.dumps({"cmd": name, "ok": ok}))

    def state_loop(self):
        while True:
            try:
                st = self.backend.read_state_file()
                if st:
                    self.mqtt.publish(self.topic("state_raw"),
                                      st.hex(), retain=False)
                lines, self.log_off = self.backend.tail_dps(self.log_off)
                for ln in lines:
                    self.mqtt.publish(self.topic("dp_log"), ln)
                m = self.backend.read_map()
                if m:
                    self.mqtt.publish(self.topic("map"), m.hex())
            except Exception as e:
                debug("state loop error: %s" % e)
            time.sleep(self.state_interval)

    def run(self):
        self.mqtt.on_message(self.on_command)
        self.mqtt.start()
        self.publish_discovery()
        self.state_loop()


# ---------------------------------------------------------------- main ------
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1", help="MQTT broker host")
    ap.add_argument("--port", type=int, default=1883)
    ap.add_argument("--user", default="")
    ap.add_argument("--password", default="")
    ap.add_argument("--state-interval", type=int, default=5)
    ap.add_argument("--probe", action="store_true",
                    help="inspect local interfaces and exit (no MQTT)")
    args = ap.parse_args()

    backend = BvBackend()

    if args.probe:
        print("== TCP %d map server ==" % MAP_PORT)
        m = backend.read_map()
        print("map reply: %d bytes" % len(m))
        print("== state file %s ==" % STATE_FILE)
        print("state: %d bytes" % len(backend.read_state_file()))
        print("== tyclient log tail ==")
        lines, _ = backend.tail_dps(0)
        for ln in lines[-20:]:
            print(ln)
        return 0

    mqtt = Mqtt(args.host, args.port, args.user, args.password,
                "x600bridge-%d" % os.getpid())
    Bridge(mqtt, backend, args.state_interval).run()
    return 0


if __name__ == "__main__":
    sys.exit(main())