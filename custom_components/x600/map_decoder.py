"""Minimal protobuf decoder for the X600 map stream.

The robot's map is a `sweeper.MapData` protobuf (see hass-neatsvor's
sweeper_map.proto). We only need a few fields, so this is a hand-rolled wire
parser with no protobuf dependency:

  MapData      f2 width, f3 height,
               f5 map_info{ f2 data: repeated int32 cells },
               f7 planning_info{ f3 select_rooms: repeated int32 },
               f8 room_info{ f1 room_names: RoomName{ f1 id, f2 name } }

Cells pack type+room in one int32: type = v & 0b11 (1 floor, 2 wall),
room_id = (v >> 2) & 0b111111.
"""
from __future__ import annotations


def _varint(buf: bytes, p: int):
    r = s = 0
    while True:
        x = buf[p]
        p += 1
        r |= (x & 0x7F) << s
        if not x & 0x80:
            return r, p
        s += 7


def _fields(buf: bytes):
    p = 0
    n = len(buf)
    while p < n:
        key, p = _varint(buf, p)
        f, wt = key >> 3, key & 7
        if wt == 0:
            v, p = _varint(buf, p)
            yield f, wt, v
        elif wt == 2:
            ln, p = _varint(buf, p)
            yield f, wt, buf[p:p + ln]
            p += ln
        elif wt == 5:
            p += 4
        elif wt == 1:
            p += 8
        else:
            return


def _packed_ints(buf: bytes):
    p = 0
    while p < len(buf):
        v, p = _varint(buf, p)
        yield v


def parse_map(data: bytes) -> dict:
    out = {"width": 0, "height": 0, "cells": [], "room_names": [], "select_rooms": []}
    for f, wt, v in _fields(data):
        if f == 2 and wt == 0:
            out["width"] = v
        elif f == 3 and wt == 0:
            out["height"] = v
        elif f == 5 and wt == 2:                      # map_info
            for f2, wt2, v2 in _fields(v):
                if f2 == 2:                           # data cells
                    out["cells"] += list(_packed_ints(v2)) if wt2 == 2 else [v2]
        elif f == 7 and wt == 2:                      # planning_info
            for f2, wt2, v2 in _fields(v):
                if f2 == 3:
                    out["select_rooms"] += list(_packed_ints(v2)) if wt2 == 2 else [v2]
        elif f == 8 and wt == 2:                      # room_info
            for f2, wt2, v2 in _fields(v):
                if f2 == 1:                           # RoomName
                    rid, name = None, ""
                    for f3, wt3, v3 in _fields(v2):
                        if f3 == 1 and wt3 == 0:
                            rid = v3
                        elif f3 == 2 and wt3 == 2:
                            name = v3.decode("utf-8", "replace")
                    if rid is not None:
                        out["room_names"].append({"id": rid, "name": name})
    return out


def parse_rooms_attr(text: str) -> list:
    """Parse room_attributes.txt: room_id/room_name/fan_level/water_level blocks."""
    rooms: list = []
    cur = None
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("room_id:"):
            cur = {"id": int(line.split(":")[1]), "name": "", "fan": None, "water": None}
            rooms.append(cur)
        elif cur is None:
            continue
        elif line.startswith("room_name:"):
            cur["name"] = line.split(":", 1)[1].strip()
        elif line.startswith("fan_level:"):
            cur["fan"] = int(line.split(":")[1])
        elif line.startswith("water_level:"):
            cur["water"] = int(line.split(":")[1])
    return rooms


def rooms_from_cells(decoded: dict) -> dict:
    """room_id -> list of (x, y) floor cells."""
    w = decoded["width"] or 1
    rooms: dict = {}
    for i, v in enumerate(decoded["cells"]):
        if (v & 0b11) == 1:
            rooms.setdefault((v >> 2) & 0b111111, []).append((i % w, i // w))
    return rooms