"""Button entities for the Neatsvor X600."""
from __future__ import annotations

from homeassistant.components.button import ButtonEntity
from homeassistant.config_entries import ConfigEntry
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity import DeviceInfo

from .const import DOMAIN


class X600MapButton(ButtonEntity):
    _attr_name = "Request map"
    _attr_unique_id = "x600_map_req"

    def __init__(self, hub) -> None:
        self._hub = hub

    @property
    def device_info(self) -> DeviceInfo:
        return DeviceInfo(identifiers={(DOMAIN, self._hub.base)}, name="Neatsvor X600")

    async def async_press(self) -> None:
        await self._hub.async_send(self.hass, "map_req", "")


async def async_setup_entry(hass: HomeAssistant, entry: ConfigEntry, async_add_entities) -> bool:
    hub = hass.data[DOMAIN][entry.entry_id]
    async_add_entities([X600MapButton(hub)])
    return True