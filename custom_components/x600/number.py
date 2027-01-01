"""Number entities for the Neatsvor X600 (active map, volume)."""
from __future__ import annotations

from homeassistant.components.number import NumberEntity
from homeassistant.config_entries import ConfigEntry
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity import DeviceInfo

from .const import DOMAIN


class X600Number(NumberEntity):
    def __init__(self, hub, name: str, unique: str, mn: float, mx: float) -> None:
        self._hub = hub
        self._attr_name = name
        self._attr_unique_id = unique
        self._attr_native_min_value = mn
        self._attr_native_max_value = mx
        self._attr_native_step = 1

    @property
    def device_info(self) -> DeviceInfo:
        return DeviceInfo(identifiers={(DOMAIN, self._hub.base)}, name="Neatsvor X600")


class X600ActiveMap(X600Number):
    def __init__(self, hub) -> None:
        super().__init__(hub, "Active map", "x600_active_map", 1, 5)

    async def async_set_native_value(self, value: float) -> None:
        await self._hub.async_send(self.hass, "map_sel", str(int(value)))


class X600Volume(X600Number):
    def __init__(self, hub) -> None:
        super().__init__(hub, "Volume", "x600_volume", 0, 100)

    async def async_set_native_value(self, value: float) -> None:
        await self._hub.async_send(self.hass, "cmd", f"set_volume:{int(value)}")


async def async_setup_entry(hass: HomeAssistant, entry: ConfigEntry, async_add_entities) -> bool:
    hub = hass.data[DOMAIN][entry.entry_id]
    async_add_entities([X600ActiveMap(hub), X600Volume(hub)])
    return True