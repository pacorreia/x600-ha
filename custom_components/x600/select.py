"""Select entities for the Neatsvor X600 (fan + water)."""
from __future__ import annotations

from homeassistant.components.select import SelectEntity
from homeassistant.config_entries import ConfigEntry
from homeassistant.core import HomeAssistant, callback
from homeassistant.helpers.entity import DeviceInfo

from .const import DOMAIN, FAN_LEVELS, WATER_LEVELS


class X600Select(SelectEntity):
    def __init__(self, hub, topic: str, name: str, unique: str, options: list,
                 default: str | None = None) -> None:
        self._hub = hub
        self._topic = topic
        self._default = default
        self._attr_name = name
        self._attr_unique_id = unique
        self._attr_options = options

    @property
    def device_info(self) -> DeviceInfo:
        return DeviceInfo(identifiers={(DOMAIN, self._hub.base)}, name="Neatsvor X600")

    @property
    def current_option(self):
        # /water is only published when the robot logs WaterTankShift, so fall
        # back to the neutral default until a real value arrives.
        return self._hub.state.get(self._topic) or self._default

    @callback
    def _update(self) -> None:
        self.schedule_update_ha_state()

    async def async_added_to_hass(self) -> None:
        self._hub.add_listener(self._update)

    async def async_will_remove_from_hass(self) -> None:
        self._hub.remove_listener(self._update)

    async def async_select_option(self, option: str) -> None:
        await self._hub.async_send(self.hass, self._topic, option)


class X600RoomSelect(SelectEntity):
    """Pick a room by name; publishes its id to /rooms (zone_clean)."""

    _attr_name = "Room"
    _attr_unique_id = "x600_room"

    def __init__(self, hub) -> None:
        self._hub = hub

    @property
    def device_info(self) -> DeviceInfo:
        return DeviceInfo(identifiers={(DOMAIN, self._hub.base)}, name="Neatsvor X600")

    @property
    def options(self) -> list:
        return [r["name"] for r in (self._hub.map or {}).get("room_names", [])]

    @callback
    def _update(self) -> None:
        self.schedule_update_ha_state()

    async def async_added_to_hass(self) -> None:
        self._hub.add_listener(self._update)

    async def async_will_remove_from_hass(self) -> None:
        self._hub.remove_listener(self._update)

    async def async_select_option(self, option: str) -> None:
        for r in (self._hub.map or {}).get("room_names", []):
            if r["name"] == option:
                await self._hub.async_send(self.hass, "rooms", str(r["id"]))
                return


async def async_setup_entry(hass: HomeAssistant, entry: ConfigEntry, async_add_entities) -> bool:
    hub = hass.data[DOMAIN][entry.entry_id]
    async_add_entities([
        X600Select(hub, "fan", "Fan", "x600_fan", FAN_LEVELS),
        X600Select(hub, "water", "Water", "x600_water", WATER_LEVELS, default="default"),
        X600RoomSelect(hub),
    ])
    return True