"""The Neatsvor X600 integration.

Talks to the x600_bridged daemon over MQTT. The daemon owns the robot link;
this integration only consumes its topics and publishes commands back.
"""
from __future__ import annotations

from homeassistant.components import mqtt
from homeassistant.config_entries import ConfigEntry
from homeassistant.core import HomeAssistant

from .const import DOMAIN, TOPIC_BATTERY, TOPIC_ERROR, TOPIC_FAN, TOPIC_STATE, TOPIC_VSTATE, TOPIC_WATER
from .map_decoder import parse_map

PLATFORMS = ["vacuum", "sensor", "select", "button", "number", "text"]

_SUB_TOPICS = (TOPIC_STATE, TOPIC_VSTATE, TOPIC_BATTERY, TOPIC_ERROR, TOPIC_FAN, TOPIC_WATER, "map")


class X600Hub:
    """Caches the latest MQTT payload per topic and notifies listeners."""

    def __init__(self, entry: ConfigEntry) -> None:
        self.base = entry.data["base_topic"].rstrip("/")
        self.state: dict[str, str] = {}
        self.map: dict | None = None
        self._listeners: list = []
        self._removes: list = []

    def add_listener(self, cb) -> None:
        self._listeners.append(cb)

    def remove_listener(self, cb) -> None:
        if cb in self._listeners:
            self._listeners.remove(cb)

    def notify(self) -> None:
        for cb in list(self._listeners):
            cb()

    async def _on_message(self, msg) -> None:
        suffix = msg.topic[len(self.base):].lstrip("/")
        self.state[suffix] = msg.payload
        if suffix == "map":
            try:
                self.map = parse_map(bytes.fromhex(msg.payload))
            except (ValueError, IndexError):
                self.map = None
        self.notify()

    async def async_setup(self, hass: HomeAssistant) -> None:
        for t in _SUB_TOPICS:
            remove = await mqtt.async_subscribe(hass, f"{self.base}/{t}", self._on_message)
            self._removes.append(remove)

    async def async_send(self, hass: HomeAssistant, topic: str, payload: str) -> None:
        await mqtt.async_publish(hass, f"{self.base}/{topic}", payload)

    async def async_shutdown(self) -> None:
        for rm in self._removes:
            rm()
        self._removes.clear()


async def async_setup_entry(hass: HomeAssistant, entry: ConfigEntry) -> bool:
    hub = X600Hub(entry)
    await hub.async_setup(hass)
    hass.data.setdefault(DOMAIN, {})[entry.entry_id] = hub
    await hass.config_entries.async_forward_entry_setups(entry, PLATFORMS)
    return True


async def async_unload_entry(hass: HomeAssistant, entry: ConfigEntry) -> bool:
    hub = hass.data.get(DOMAIN, {}).pop(entry.entry_id, None)
    if hub:
        await hub.async_shutdown()
    return await hass.config_entries.async_unload_platforms(entry, PLATFORMS)