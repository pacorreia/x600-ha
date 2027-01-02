"""Sensor entities for the Neatsvor X600."""
from __future__ import annotations

from homeassistant.components.sensor import SensorDeviceClass, SensorEntity, SensorStateClass
from homeassistant.config_entries import ConfigEntry
from homeassistant.core import HomeAssistant, callback
from homeassistant.helpers.entity import DeviceInfo

from .const import DOMAIN, raw_state
from .vacuum import map_state


class X600Sensor(SensorEntity):
    def __init__(self, hub, key: str, name: str, unique: str) -> None:
        self._hub = hub
        self._key = key
        self._attr_name = name
        self._attr_unique_id = unique

    @property
    def device_info(self) -> DeviceInfo:
        return DeviceInfo(identifiers={(DOMAIN, self._hub.base)}, name="Neatsvor X600")

    @callback
    def _update(self) -> None:
        self.schedule_update_ha_state()

    async def async_added_to_hass(self) -> None:
        self._hub.add_listener(self._update)

    async def async_will_remove_from_hass(self) -> None:
        self._hub.remove_listener(self._update)


class X600Battery(X600Sensor):
    _attr_device_class = SensorDeviceClass.BATTERY
    _attr_state_class = SensorStateClass.MEASUREMENT
    _attr_native_unit_of_measurement = "%"

    def __init__(self, hub) -> None:
        super().__init__(hub, "battery", "Battery", "x600_battery")

    @property
    def native_value(self):
        v = self._hub.state.get("battery")
        try:
            return int(float(v))
        except (TypeError, ValueError):
            return None


class X600Error(X600Sensor):
    def __init__(self, hub) -> None:
        super().__init__(hub, "error", "Error", "x600_error")

    @property
    def native_value(self):
        v = self._hub.state.get("error")
        if not v or v == "none":
            return "none"
        return v


STATE_OPTIONS = ["unknown", "idle", "cleaning", "docked", "returning", "paused", "error"]


class X600State(X600Sensor):
    _attr_device_class = SensorDeviceClass.ENUM
    _attr_options = STATE_OPTIONS

    def __init__(self, hub) -> None:
        super().__init__(hub, "vstate", "State", "x600_state")

    @property
    def native_value(self):
        raw = raw_state(self._hub)
        return map_state(raw) if raw else "unknown"


class X600Rooms(X600Sensor):
    """Room table decoded from the map protobuf."""

    def __init__(self, hub) -> None:
        super().__init__(hub, "map", "Rooms", "x600_rooms")

    @property
    def native_value(self):
        names = [r["name"] for r in self._hub.rooms if r["name"]]
        return ", ".join(names) or "none"

    @property
    def extra_state_attributes(self):
        return {
            "rooms": {str(r["id"]): r["name"] for r in self._hub.rooms},
            "fan_levels": {str(r["id"]): r["fan"] for r in self._hub.rooms},
            "water_levels": {str(r["id"]): r["water"] for r in self._hub.rooms},
            "contours": self._hub.geo,
        }


class X600Position(X600Sensor):
    """Raw robot pose from Tuya DP 6/7, published as "x,y"."""

    def __init__(self, hub) -> None:
        super().__init__(hub, "pos", "Position", "x600_position")

    @property
    def native_value(self):
        return self._hub.state.get("pos")


async def async_setup_entry(hass: HomeAssistant, entry: ConfigEntry, async_add_entities) -> bool:
    hub = hass.data[DOMAIN][entry.entry_id]
    async_add_entities([X600Battery(hub), X600Error(hub), X600State(hub), X600Rooms(hub), X600Position(hub)])
    return True