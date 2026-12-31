"""Config flow for the Neatsvor X600 integration."""
from __future__ import annotations

import voluptuous as vol

from homeassistant.config_entries import ConfigFlow
from homeassistant.data_entry_flow import FlowResult

from .const import DOMAIN

DEFAULT_BASE_TOPIC = "x600_bridge/x600"


class X600ConfigFlow(ConfigFlow, domain=DOMAIN):
    """Handle a config flow for X600."""

    VERSION = 1

    async def async_step_user(self, user_input: dict | None = None) -> FlowResult:
        errors: dict = {}
        if user_input is not None:
            return self.async_create_entry(title="Neatsvor X600", data=user_input)

        schema = vol.Schema(
            {
                vol.Required("base_topic", default=DEFAULT_BASE_TOPIC): str,
            }
        )
        return self.async_show_form(step_id="user", data_schema=schema, errors=errors)