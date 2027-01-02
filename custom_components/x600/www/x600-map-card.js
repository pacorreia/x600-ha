/* X600 map card: room polygons + robot marker, click a room to select it.
 *
 * Config:
 *   type: custom:x600-map-card
 *   rooms_entity: sensor.x600_rooms      (default)
 *   position_entity: sensor.x600_position (default)
 *   room_select: select.x600_room         (default)
 *   pos_scale: 0.01     # DP 6/7 units -> meters
 *   follow: false       # center the view on the robot
 *   zoom: 0             # view width in meters (0 = fit whole map)
 */
const PALETTE = [
  "#4c9f70", "#5b8db8", "#c98a3d", "#9a6fb8", "#b85b5b",
  "#5bb8a4", "#b8a45b", "#6f7fb8", "#b86f9a", "#7fb86f", "#8a8a8a",
];

function parseContours(text) {
  const out = [];
  if (!text) return out;
  for (const line of text.split("\n")) {
    const m = line.match(/^contour_(\d+):\s*(\d+)((?:\s+-?\d+(?:\.\d+)?)+)/);
    if (!m) continue;
    const nums = m[3].trim().split(/\s+/).map(Number);
    const pts = [];
    for (let i = 0; i + 1 < nums.length; i += 2) pts.push([nums[i], nums[i + 1]]);
    out.push({ id: Number(m[1]), pts });
  }
  return out;
}

function centroid(pts) {
  let x = 0, y = 0;
  for (const p of pts) { x += p[0]; y += p[1]; }
  return [x / pts.length, y / pts.length];
}

class X600MapCard extends HTMLElement {
  setConfig(config) {
    this._config = {
      rooms_entity: "sensor.x600_rooms",
      position_entity: "sensor.x600_position",
      room_select: "select.x600_room",
      pos_scale: 0.01,
      follow: false,
      zoom: 0,
      ...config,
    };
    if (!this.shadow) {
      this.attachShadow({ mode: "open" });
      this.shadow = this.shadowRoot;
    }
  }

  set hass(hass) {
    this._hass = hass;
    this._render();
  }

  getCardSize() { return 6; }

  _roomName(hass, id) {
    const ent = hass.states[this._config.rooms_entity];
    const rooms = ent && ent.attributes && ent.attributes.rooms;
    return rooms && rooms[String(id)] ? rooms[String(id)] : `Room ${id}`;
  }

  _roomMeta(hass, id) {
    const ent = hass.states[this._config.rooms_entity];
    const a = (ent && ent.attributes) || {};
    const fan = a.fan_levels && a.fan_levels[String(id)];
    const water = a.water_levels && a.water_levels[String(id)];
    return `fan ${fan ?? "?"} / water ${water ?? "?"}`;
  }

  _selectRoom(name) {
    if (!this._hass) return;
    this._hass.callService("select", "select_option", {
      entity_id: this._config.room_select,
      option: name,
    });
  }

  _render() {
    const hass = this._hass;
    if (!hass || !this._config) return;
    const ent = hass.states[this._config.rooms_entity];
    const contours = parseContours(ent && ent.attributes && ent.attributes.contours);
    const posEnt = hass.states[this._config.position_entity];
    let robot = null;
    if (posEnt && posEnt.state && posEnt.state.includes(",")) {
      const [x, y] = posEnt.state.split(",").map(Number);
      if (isFinite(x) && isFinite(y)) robot = [x * this._config.pos_scale, y * this._config.pos_scale];
    }

    let minX = Infinity, minY = Infinity, maxX = -Infinity, maxY = -Infinity;
    for (const c of contours) for (const [x, y] of c.pts) {
      minX = Math.min(minX, x); maxX = Math.max(maxX, x);
      minY = Math.min(minY, y); maxY = Math.max(maxY, y);
    }
    if (!isFinite(minX)) { minX = minY = 0; maxX = maxY = 10; }
    const pad = 0.5;
    minX -= pad; minY -= pad; maxX += pad; maxY += pad;
    let vw = this._config.zoom || (maxX - minX);
    let vh = vw * (maxY - minY) / (maxX - minX);
    let vx = minX, vy = minY;
    if (this._config.follow && robot) {
      vx = robot[0] - vw / 2;
      vy = robot[1] - vh / 2;
    }

    const polys = contours.map((c) => {
      const name = this._roomName(hass, c.id);
      const meta = this._roomMeta(hass, c.id);
      const d = c.pts.map((p, i) => `${i ? "L" : "M"}${p[0]},${p[1]}`).join(" ") + " Z";
      const [cx, cy] = centroid(c.pts);
      return `<g>
        <path d="${d}" fill="${PALETTE[c.id % PALETTE.length]}" fill-opacity="0.45"
              stroke="${PALETTE[c.id % PALETTE.length]}" stroke-width="0.06"
              data-room="${c.id}" style="cursor:pointer"><title>${name} — ${meta}</title></path>
        <text x="${cx}" y="${cy}" font-size="0.45" text-anchor="middle"
              fill="var(--primary-text-color)" style="pointer-events:none">${name}</text>
      </g>`;
    }).join("");

    const dot = robot
      ? `<circle cx="${robot[0]}" cy="${robot[1]}" r="0.25" fill="var(--accent-color)"
           stroke="#fff" stroke-width="0.05"><title>robot</title></circle>`
      : "";

    this.shadow.innerHTML = `
      <ha-card>
        <div class="card-header">${this._config.name || "X600 Map"}</div>
        <svg viewBox="${vx} ${vy} ${vw} ${vh}" style="width:100%;display:block;background:rgba(0,0,0,0.05)">
          ${polys}${dot}
        </svg>
      </ha-card>`;
    this.shadow.querySelectorAll("path[data-room]").forEach((el) => {
      el.addEventListener("click", () =>
        this._selectRoom(this._roomName(hass, Number(el.dataset.room))));
    });
  }
}

customElements.define("x600-map-card", X600MapCard);
window.customCards = window.customCards || [];
window.customCards.push({
  type: "x600-map-card",
  name: "X600 Map",
  description: "Room map with robot position; click a room to select it.",
});