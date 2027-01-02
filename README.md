# X600 → Home Assistant (local, no Tuya cloud required)

Control the Neatsvor X600 from **Home Assistant only**, while keeping the stock
Tuya app working. A small daemon runs **on the robot**, mirrors the role of the
stock `tyclient`, and exposes the vacuum over **MQTT** so HA gets a native
`vacuum` entity + sensors.

```
                 ┌────────────── robot (OpenWrt Linux, ARM) ──────────────┐
 phone ─ Tuya ─▶ │ tyclient ──shm/MsgQ──▶ bvrobot (SLAM, HSM, motors)     │
   app  cloud    │   (stock)                ▲                              │
                 │                          │ dev_ctr_cmd_enum cmds        │
 HA ◀── MQTT ──▶ │ x600_bridged (static C) ──┘   + reads TCP-1234 map,      │
                 │   (this folder)                state.pbstream, ty log   │
                 └──────────────────────────────────────────────────────────┘
```

## What the firmware actually is (reverse-engineered)

| Piece | File | Role |
|---|---|---|
| Main app | `host/bvrobot/bvrobot` | Cartographer SLAM + Ceres, HSM (`BvHsm/DockHsm/SmartCleanHsm/SpotCleanHsm/ManualHsm`), LiDAR on **UART1**, chassis MCU on **UART2**. State file `/mnt/UDISK/data/state.pbstream`. **State + commands are JSON over SysV MsgQ**: bvrobot reads **MQ1**, writes **MQ2** (`kBV_RobotState`/`kBV_RobotSetting`/`kBV_RobotInfo` out; `kSet_*` cmds in). Port 1234 map server exists in code but is **not always listening** (map also via Tuya DP `kRequestMapTrj`). |
| Tuya client | `host/ty/tyclient.bin` | Tuya IoT SDK (MQTT+HTTP, productKey `zcpce4xrxhx4ep05`), DP model, AP pairing `tyuuid-<mac>`, listens on **TCP 6668**, talks to bvrobot over the same **MsgQ** (nlohmann-json `CmdEnum`/`CmdRsp`). Supervised by `/usr/ty/daemon`. |
| 2nd cloud | `host/yg/ygclient.bin` | log upload client. |
| Update | `Update.cmd` | plink/pscp over SSH, `root` / `Bv2018`. |

**Key finding:** there is **no LAN control API**. Control flows
phone → Tuya cloud → `tyclient` → shm IPC → `bvrobot`. The only local network
surface is the port-1234 map dump server. That's why a bridge (not just a
re-pointed integration) is the right fix.

## Files

- `bridge/x600_bridged.c` — **the bridge** (primary): static, dependency-free C
  daemon with an embedded MQTT 3.1.1 client. No Python, no libmosquitto.
- `bridge/Makefile` — `make native` (test) / `make arm` (ARM EABI5 static) /
  `make musl` (ARM musl static).
- `bridge/S99x600bridge` — OpenWrt `rc.common` autostart (alongside tyclient).
- `bridge/probe.sh` — run on the robot to confirm interfaces + command channel.
- `bridge/x600_bridge.py` — optional Python variant (same topics/HA config) if
  you'd rather not cross-compile.
- `ha/configuration.yaml` — HA side (mostly optional; bridge self-discovers).

## Deploy

1. **Probe first** (confirms everything and reveals the command framing):
   ```sh
   ssh root@<robot-ip>          # pw Bv2018  (or 192.168.99.1 in AP mode)
   sh probe.sh
   ```
2. **Build the static binary** (on your dev host):
   ```sh
   cd bridge && make arm        # -> build/x600_bridged.arm
   ```
   A fully-static binary has no libc dependency, so it runs on the robot's musl
   as-is. (No ARM toolchain? `make native` + run it off-device on the HA host,
   or use `x600_bridge.py`.)
3. **Copy it over**: `scp build/x600_bridged.arm root@<ip>:/usr/ty/x600_bridged`.
4. **Point it at your broker** (edit `S99x600bridge`: `BROKER`, `USER`, `PASS`),
   install + start:
   ```sh
   cp S99x600bridge /etc/init.d/ && chmod +x /etc/init.d/S99x600bridge
   /etc/init.d/S99x600bridge start
   ```
5. In HA, ensure the **Mosquitto broker** add-on runs; entities appear via
   discovery (`vacuum.x600_vacuum`, sensors). `ha/configuration.yaml` is the
   manual fallback.

`tyclient` is untouched, so the Tuya app keeps working.

## Confirmed on-device (read-only SSH, 2026-12-31)

- OS is **Tina Linux** 3.4.39 armv7l (not OpenWrt); `tyclient` is kept alive by
  `/usr/ty/daemon` (restarts it, rotates `TYsdk.log` at 10 MB).
- **State source used by the bridge**: the `kBV_RobotState` JSON block in
  `/mnt/UDISK/bvlog/bvrobot.log` (BatteryLevel/FanStatus/WorkStatus/ErrorInfo/
  WarningInfo/CleanArea/CleanTime) — parsed and republished over MQTT.
- **Command path (captured live via strace)**: SysV MsgQ, `msgbuf{long mtype;
  char mtext[]}` with `mtext` = JSON. Enum ints: **2** = `kBV_RobotState`,
  **4** = setting/volume, **16** = command (`{"Cmd":"map_change",...}`).
  `bv_send_command()` now `msgsnd`s `{"Cmd":...}` at mtype 16 to queue 32769
  (the `/usr/ty/x600_cmd` helper remains an override).
- `/state.pbstream` is at `/mnt/UDISK/data/`, and TCP 1234 is **not** listening by
  default — so the bridge prefers the log-JSON state and treats the map port as
  optional.
- **Speak is not native TTS**: the robot plays bundled wavs via `/usr/bin/aplay`
  (ALSA). Presets live in `/overlay/usr/default/*.wav` (welcome, auto_clean,
  room_clean, charging, bump_stuck, cliff_trigger, no_dust_box, destination,
  exploration, go_sleeping, dust_collection, mop_clean, ...). The bridge's `/say`
  topic takes a sound *name* and execs `aplay <name>.wav`; HA maps events to
  sounds in `script.x600_say`.

## Home Assistant custom integration

`custom_components/x600/` is a native HA integration (config flow + vacuum +
battery/error/state sensors + fan/water selects) that consumes the bridge's MQTT
topics instead of the YAML platform. Install by copying it into your HA config's
`custom_components/` and restarting, then add **Neatsvor X600** under
Devices & Services (base topic defaults to `x600_bridge/x600`; requires the MQTT
integration). Also installable via HACS as a custom repository.

## Dashboard

`dashboards/x600-dashboard.yaml` is a ready Lovelace dashboard: map card plus
every control (start/pause/stop/dock, fan, water, room, volume, active map,
say, request map) and the battery/state/position/error sensors.

The map card (`custom_components/x600/www/x600-map-card.js`) draws the room
polygons from `room_contours.txt`, labels them, moves a dot for the robot
(`sensor.x600_position`, raw Tuya DP 6/7 pose) and selects a room on click.

Setup:

1. Settings → Dashboards → ⋮ → Resources → add `/x600/x600-map-card.js`
   (type: Module Loader).
2. Create a dashboard (or edit one) and paste `dashboards/x600-dashboard.yaml`.

Card options: `follow: true` centers the view on the robot, `zoom` sets the
view width in meters, `pos_scale` converts DP pose units to meters (default
0.01 — tune once you see live positions).

## Why static C (and not Python)?

OpenWrt boards usually have no Python and no paho. The C daemon embeds its own
MQTT client and links nothing, so one `scp`'d binary is the whole deployment.
The Python bridge is kept as a drop-in alternative with identical topics and HA
config — pick whichever fits your toolchain.