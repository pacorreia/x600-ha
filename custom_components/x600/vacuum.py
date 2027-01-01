"""Vacuum entity for the Neatsvor X600."""
from __future__ import annotations

import json

from homeassistant.components.vacuum import StateVacuumEntity, VacuumEntityFeature
from homeassistant.config_entries import ConfigEntry
from homeassistant.core import HomeAssistant, callback
from homeassistant.helpers.entity import DeviceInfo

from .const import DOMAIN, raw_state

# Prefix match, same order as map_vac_state() in x600_bridged.c.
_STATE_MAP = (
    ("error", ("Error", "Err", "Fault", "Malfunction")),
    ("docked", ("Charge", "Dock", "Pile")),
    ("cleaning", ("Clean", "SmartClean", "Relocation", "DustCollect")),
    ("paused", ("Pause",)),
    ("returning", ("Return", "Back", "GoDock")),
    ("idle", ("Idle", "Standby", "Sleep", "Ready")),
)


def map_state(raw: str) -> str:
    for ha, prefixes in _STATE_MAP:
        for p in prefixes:
            if raw.lower().startswith(p.lower()):
                return ha
    return "unknown"


def fan_verb(percent: int) -> str:
    if percent <= 25:
        return "quiet"
    if percent <= 50:
        return "normal"
    if percent <= 75:
        return "strong"
    return "max"


class X600Vacuum(StateVacuumEntity):
    _attr_name = "X600 Vacuum"
    _attr_unique_id = "x600_vacuum"
    _attr_supported_features = (
        VacuumEntityFeature.START
        | VacuumEntityFeature.PAUSE
        | VacuumEntityFeature.STOP
        | VacuumEntityFeature.RETURN_HOME
        | VacuumEntityFeature.FAN_SPEED
        | VacuumEntityFeature.STATE
    )
    # 2026.12 reads fan_speed_list when building capability attributes.
    _attr_fan_speed_list = [25, 50, 75, 100]

    def __init__(self, hub) -> None:
        self._hub = hub

    @property
    def device_info(self) -> DeviceInfo:
        return DeviceInfo(identifiers={(DOMAIN, self._hub.base)}, name="Neatsvor X600",
                          manufacturer="Neatsvor", model="X600")

    @property
    def state(self) -> str:
        raw = raw_state(self._hub)
        return map_state(raw) if raw else "unknown"

    @callback
    def _update(self) -> None:
        self.schedule_update_ha_state()

    async def async_added_to_hass(self) -> None:
        self._hub.add_listener(self._update)

    async def async_will_remove_from_hass(self) -> None:
        self._hub.remove_listener(self._update)

    async def _cmd(self, verb: str) -> None:
        await self._hub.async_send(self.hass, "cmd", json.dumps({"command": verb}))

    async def async_start(self) -> None:
        await self._cmd("start")

    async def async_pause(self) -> None:
        await self._cmd("pause")

    async def async_stop(self) -> None:
        await self._cmd("stop")

    async def async_return_to_base(self) -> None:
        await self._cmd("return_to_base")

    @property
    def fan_speed(self) -> str | None:
        return self._hub.state.get("fan")

    async def async_set_fan_speed(self, fan_speed: int) -> None:
        await self._hub.async_send(self.hass, "fan", fan_verb(fan_speed))


async def async_setup_entry(hass: HomeAssistant, entry: ConfigEntry, async_add_entities) -> bool:
    hub = hass.data[DOMAIN][entry.entry_id]
    async_add_entities([X600Vacuum(hub)])
    return True