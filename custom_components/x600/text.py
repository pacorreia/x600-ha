"""Text entity for the Neatsvor X600 (rooms to clean)."""
from __future__ import annotations

from homeassistant.components.text import TextEntity
from homeassistant.config_entries import ConfigEntry
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity import DeviceInfo

from .const import DOMAIN


class X600Rooms(TextEntity):
    _attr_name = "Rooms"
    _attr_unique_id = "x600_rooms"
    # Write-only command field; 2026.12 reads native_value at add time.
    _attr_native_value = ""

    def __init__(self, hub) -> None:
        self._hub = hub

    @property
    def device_info(self) -> DeviceInfo:
        return DeviceInfo(identifiers={(DOMAIN, self._hub.base)}, name="Neatsvor X600")

    async def async_set_value(self, value: str) -> None:
        # comma-separated room ids -> bridge /rooms -> zone_clean
        await self._hub.async_send(self.hass, "rooms", value)


class X600Say(TextEntity):
    """Type a message; the bridge speaks it on the robot."""

    _attr_name = "Say"
    _attr_unique_id = "x600_say"
    _attr_native_value = ""

    def __init__(self, hub) -> None:
        self._hub = hub

    @property
    def device_info(self) -> DeviceInfo:
        return DeviceInfo(identifiers={(DOMAIN, self._hub.base)}, name="Neatsvor X600")

    async def async_set_value(self, value: str) -> None:
        await self._hub.async_send(self.hass, "say", value)


async def async_setup_entry(hass: HomeAssistant, entry: ConfigEntry, async_add_entities) -> bool:
    hub = hass.data[DOMAIN][entry.entry_id]
    async_add_entities([X600Rooms(hub), X600Say(hub)])
    return True