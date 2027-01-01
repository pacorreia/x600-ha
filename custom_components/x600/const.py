"""Constants for the Neatsvor X600 integration."""
from __future__ import annotations

import json

DOMAIN = "x600"

# Topics the x600_bridged daemon publishes / subscribes to, relative to the
# base topic (default "x600_bridge/x600").
TOPIC_STATE = "state"      # raw WorkStatus from the robot
TOPIC_VSTATE = "vstate"    # bridge-mapped HA state
TOPIC_BATTERY = "battery"  # percent
TOPIC_ERROR = "error"      # error string or "none"
TOPIC_FAN = "fan"          # quiet|normal|strong|max
TOPIC_WATER = "water"      # low|high|off|default
TOPIC_CMD = "cmd"          # inbound commands {"command": "..."}

FAN_LEVELS = ["quiet", "normal", "strong", "max"]
WATER_LEVELS = ["low", "high", "off", "default"]


def raw_state(hub) -> str:
    """Latest robot state string; /vstate arrives as {"state": "..."} JSON."""
    v = hub.state.get("vstate") or hub.state.get("state") or ""
    if v.startswith("{"):
        try:
            v = json.loads(v).get("state") or ""
        except ValueError:
            v = ""
    return v