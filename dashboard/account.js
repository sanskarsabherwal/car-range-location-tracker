/*
File:        account.js
Module:      dashboard
Description: Account features of the dashboard when it is served by the Function App with
             the dashboard API (cloud/functions/api.py), MS2 E9, E11, E15, plan G:
               - who is signed in, and Sign out
               - link a device by its ID (E11), or view one someone else has linked
               - arm / disarm theft alerts (E7)
               - settings: vehicle, tank size, low range threshold, ntfy phone alerts (E5, E8)
               - live map fed from the API every 10 s (E1), last parked (E2)
               - trip history from the database (E4), alerts (E7, E8), device health (E15)
             If /api/me does not answer (demo drive, live_feed.py, plain file server) this does
             nothing and the page works as before. Uses index.html's functions and state
             (addMessages, render, selectedDevice, fmtTime, ...), so it loads after it.
Author(s):   Evan Sipple
Created:     2026-12-15
Revision:    0.1, 2026-12-15, first version
             0.2, 2026-12-16, view someone else's device by its ID
*/

"use strict";

// Seconds between polls for new messages: one tel period (MS2 E1), so the map stays within
// E1's 30 s of the sample time.
const CLOUD_POLL_S = 10;

// Seconds between refreshes of trips, alerts and health. Our choice: trips, alerts and
// health change rarely, so once a minute is enough.
const CLOUD_LISTS_S = 60;

// Characters in a generated ntfy topic after the prefix: 24 base-36 characters is about 124
// bits, far too many to guess (our choice).
const TOPIC_RANDOM_CHARS = 24;

// Where the browser remembers the ID of someone else's device being viewed
const VIEWED_KEY = "viewedDevice";

const cloud = {
    on: false,           // true once /api/me answered
    devices: [],         // from /api/me (owned: true), plus the viewed one (owned: false)
    vehicles: [],        // from /api/vehicles
    trips: [],           // from /api/devices/{id}/trips, newest first
    tripDetails: new Map(),  // trip_id -> its route, top speed and fuel levels, once loaded
    lastTs: null,        // newest message time seen, Unix s, for ?since=
    pollTimer: null,
    listTimer: null,
};

/** Calls the dashboard API. Returns the parsed JSON; throws Error(message) on failure,
    with the HTTP status in .status. */
async function apiCall(method, path, body) {
    const res = await fetch(`/api/${path}`, {
        method,
        headers: body ? { "Content-Type": "application/json" } : {},
        body: body ? JSON.stringify(body) : undefined,
        cache: "no-store",
    });
    let data = {};
    try {
        data = await res.json();
    } catch (e) {
        // Not JSON: not our API (e.g. a 404 page from a plain file server)
        throw new Error(`HTTP ${res.status}`);
    }
    if (!res.ok) {
        const error = new Error(data.error || `HTTP ${res.status}`);
        error.status = res.status;
        throw error;
    }
    return data;
}

/** Shows or hides the element with this id. */
function show(id, on) {
    document.getElementById(id).hidden = !on;
}

/** Sets a note's text, red if isError. An empty text hides the note. */
function setNote(id, text, isError) {
    const el = document.getElementById(id);
    el.textContent = text;
    el.className = isError ? "note err" : "note";
    el.hidden = !text;
}

/** The device shown: the one picked in the header, else the first linked one. */
function cloudDevice() {
    return cloud.devices.find(d => d.device_id === selectedDevice) || cloud.devices[0] || null;
}

/** The user's own devices, plus the one they are viewing, if any. */
async function loadDevices(me) {
    const devices = (me || await apiCall("GET", "me")).devices.map(d => ({ ...d, owned: true }));
    const viewed = localStorage.getItem(VIEWED_KEY);
    if (viewed && !devices.some(d => d.device_id === viewed)) {
        try {
            const { device } = await apiCall("GET", `devices/${encodeURIComponent(viewed)}`);
            devices.push({ ...device, owned: false });
        } catch (e) {
            if (e.status !== 404) {
                throw e;
            }
            localStorage.removeItem(VIEWED_KEY);  // no longer linked to anyone
        }
    }
    return devices;
}

// --- Start-up ---

async function cloudStart() {
    let me;
    try {
        me = await apiCall("GET", "me");
    } catch (e) {
        return;  // no API here: demo / live_feed.py mode
    }
    cloud.on = true;
    document.getElementById("accountName").textContent = me.name || "Signed in";
    show("account", true);
    // The demo and file sources stay in the Source menu for testing; live data comes from here
    try {
        cloud.vehicles = (await apiCall("GET", "vehicles")).vehicles;
    } catch (e) {
        cloud.vehicles = [];
    }
    fillVehicleList();
    try {
        applyDevices(await loadDevices(me));
    } catch (e) {
        applyDevices(me.devices.map(d => ({ ...d, owned: true })));
        setNote("linkNote", e.message, true);
    }
    if (cloud.devices.length) {
        await cloudLoadDevice();
    }
}

/** Shows the panels that fit the user's devices. */
function applyDevices(devices) {
    cloud.devices = devices;
    const has = devices.length > 0;
    // Stays for a viewer, so they can enter another ID
    show("linkPanel", !devices.some(d => d.owned));
    show("alertsPanel", has);
    show("healthPanel", has);
    if (has && !devices.some(d => d.device_id === selectedDevice)) {
        selectedDevice = devices[0].device_id;
    }
    renderDevicePanels();
}

/** Loads everything for the selected device and starts polling. */
async function cloudLoadDevice() {
    clearInterval(cloud.pollTimer);
    clearInterval(cloud.listTimer);
    cloud.lastTs = null;
    await cloudPoll();
    await cloudLists();
    fitTrack();
    cloud.pollTimer = setInterval(cloudPoll, CLOUD_POLL_S * 1000);
    cloud.listTimer = setInterval(cloudLists, CLOUD_LISTS_S * 1000);
}

// --- Live data ---

/** Adds messages newer than the last poll to the map (E1). */
async function cloudPoll() {
    const dev = cloudDevice();
    if (!dev) {
        return;
    }
    const since = cloud.lastTs !== null ? `?since=${cloud.lastTs}` : "";
    try {
        const { messages } = await apiCall("GET",
            `devices/${encodeURIComponent(dev.device_id)}/messages${since}`);
        for (const m of messages) {
            cloud.lastTs = Math.max(cloud.lastTs || 0, m.ts);
        }
        addMessages(messages);
    } catch (e) {
        document.getElementById("statusText").textContent = `Update failed: ${e.message}`;
    }
}

/** Refreshes trips, alerts, health and the device's settings. */
async function cloudLists() {
    const dev = cloudDevice();
    if (!dev) {
        return;
    }
    const base = `devices/${encodeURIComponent(dev.device_id)}`;
    const [trips, alerts, health, devices] = await Promise.allSettled([
        apiCall("GET", `${base}/trips`), apiCall("GET", `${base}/alerts`),
        apiCall("GET", `${base}/health`), loadDevices(),
    ]);
    if (devices.status === "fulfilled") {
        cloud.devices = devices.value;
    }
    if (trips.status === "fulfilled") {
        cloud.trips = trips.value.trips;
    }
    renderDevicePanels();
    renderAlerts(alerts.status === "fulfilled" ? alerts.value.alerts : null);
    renderHealth(health.status === "fulfilled" ? health.value.errors : null);
    render();
}

// --- Trips from the database (replaces index.html's own trip splitting while signed in) ---

const renderTripsFromMessages = renderTrips;

renderTrips = function (msgs) {
    if (!cloud.on) {
        renderTripsFromMessages(msgs);
        return;
    }
    const trips = cloud.trips;
    const picked = trips.find(t => t.start === selectedTripTs);
    if (!picked) {
        selectedTripTs = null;
        // Let a trip that failed to load be tried again on the next click
        cloud.tripDetails.forEach((d, id) => d.error && cloud.tripDetails.delete(id));
    }
    const detail = picked ? cloud.tripDetails.get(picked.trip_id) : null;
    tripLine.setLatLngs(detail && detail.route ? detail.route : []);
    showTripFacts(picked ? tripFacts(picked, detail) : null);
    if (picked && !detail) {
        loadTripDetail(picked);
    }

    // Hover text of a trip row: fuel used and the MPG predicted when it started
    const rowTitle = t => (t.gallons !== null ? `${t.gallons.toFixed(3)} gal` : "no fuel data") +
        (t.mpg_pred_at_start ? ` · predicted ${t.mpg_pred_at_start.toFixed(1)} MPG` : "");
    document.getElementById("tripBody").innerHTML = trips.map(t => `
        <tr data-start="${t.start}" class="${t.start === selectedTripTs ? "sel" : ""}"
            title="${rowTitle(t)}">
            <td>${fmtTime(t.start)}</td>
            <td class="num">${fmtDuration(t.length_s)}</td>
            <td class="num">${t.miles.toFixed(2)}</td>
            <td class="num">${t.mpg ? t.mpg.toFixed(1) : "–"}</td>
        </tr>`).join("");
    const withMpg = trips.filter(t => t.mpg);
    const miles = withMpg.reduce((s, t) => s + t.miles, 0);
    const gallons = withMpg.reduce((s, t) => s + t.gallons, 0);
    document.getElementById("tripNote").textContent = trips.length
        ? `${trips.length} trip${trips.length === 1 ? "" : "s"}` +
          (gallons > 0 ? ` · ${miles.toFixed(1)} mi at ${(miles / gallons).toFixed(1)} MPG` : "") +
          ". A trip appears a few minutes after the engine is turned off." +
          " Click one to show its details and route."
        : "No trips yet. A trip appears a few minutes after the engine is turned off.";
};

/** Loads one trip's route and details, then draws it if it is still the picked one. */
async function loadTripDetail(trip) {
    const dev = cloudDevice();
    cloud.tripDetails.set(trip.trip_id, { loading: true });  // so a redraw doesn't ask again
    try {
        cloud.tripDetails.set(trip.trip_id,
            await apiCall("GET",
                `devices/${encodeURIComponent(dev.device_id)}/trips/${trip.trip_id}`));
    } catch (e) {
        cloud.tripDetails.set(trip.trip_id, { error: e.message });
    }
    if (selectedTripTs !== trip.start) {
        return;
    }
    render();
    const { route } = cloud.tripDetails.get(trip.trip_id);
    if (route && route.length) {
        document.getElementById("follow").checked = false;
        map.fitBounds(L.latLngBounds(route), { padding: [40, 40] });
    }
}

/** The picked trip's details for showTripFacts(). */
function tripFacts(t, detail) {
    // A number with its unit, or a dash when the trip has none
    const num = (v, digits, unit) =>
        v === null || v === undefined ? "–" : `${v.toFixed(digits)}${unit}`;
    const facts = [
        ["Started", fmtTime(t.start)],
        ["Ended", fmtTime(t.end)],
        ["Time", fmtDuration(t.length_s)],
        ["Idling", fmtDuration(t.idle_s || 0)],
        ["Distance", num(t.miles, 2, " mi")],
        ["Average speed", num(t.avg_speed_mph, 1, " mph")],
        ["Fuel used", num(t.gallons, 3, " gal")],
        ["MPG", num(t.mpg, 1, "")],
        ["Predicted MPG before the trip", num(t.mpg_pred_at_start, 1, "")],
    ];
    if (!detail || detail.loading) {
        facts.push(["Route", "loading…"]);
    } else if (detail.error) {
        facts.push(["Route", `could not load: ${detail.error}`]);
    } else {
        facts.push(["Top speed (10 s average)", num(detail.top_speed_mph, 1, " mph")]);
        facts.push(["Fuel level", detail.fuel_start === null ? "–"
            : `${detail.fuel_start.toFixed(1)} % → ${detail.fuel_end.toFixed(1)} %`]);
        if (!detail.route.length) {
            facts.push(["Route", "no GPS on this trip"]);
        }
    }
    return facts;
}

// --- Last known location ---

// The map draws the last 6 h of messages and the last park. When none of those has a position,
// this marks the last one the cloud saved for the device, so the car still shows (E2).
let lastKnownMarker = null;
let lastKnownShownFor = "";  // device the map was moved to, so it only jumps there once

/** The cloud device the map is showing, or null (nothing linked, or the demo drive). */
function shownCloudDevice() {
    const dev = cloud.on ? cloudDevice() : null;
    return dev && (!selectedDevice || dev.device_id === selectedDevice) ? dev : null;
}

/** Puts the device's last known location on the map. */
function renderLastKnown() {
    if (lastKnownMarker) {
        map.removeLayer(lastKnownMarker);
        lastKnownMarker = null;
    }
    const dev = shownCloudDevice();
    if (!dev || dev.last_lat === null || deviceMessages().some(m => m.lat !== undefined)) {
        return;
    }
    const here = [dev.last_lat, dev.last_lon];
    // The position can be older than last_seen: later messages may have had no GPS fix
    lastKnownMarker = L.marker(here, { icon: carIcon(0, true) })
        .bindPopup(`<b>Last known location</b><br>car last heard from ${fmtTime(dev.last_seen)}`)
        .addTo(map);
    document.getElementById("fPos").textContent =
        `${dev.last_lat.toFixed(5)}, ${dev.last_lon.toFixed(5)}`;
    if (lastKnownShownFor !== dev.device_id) {
        lastKnownShownFor = dev.device_id;
        map.setView(here, 15);
    }
}

const renderMessages = render;

render = function () {
    renderMessages();
    renderLastKnown();
};

// Heartbeats are not in the message list, so use the cloud's last_seen when it is newer
const renderStatusFromMessages = renderStatus;

renderStatus = function (msgs) {
    renderStatusFromMessages(msgs);
    const dev = shownCloudDevice();
    const last = msgs[msgs.length - 1];
    if (dev && dev.last_seen && (!last || dev.last_seen > last.ts)) {
        document.getElementById("statusDot").className = "dot stale";
        document.getElementById("statusText").textContent =
            `Last seen ${fmtAge(Date.now() / 1000 - dev.last_seen)} ago`;
    }
};

// --- Panels ---

function renderDevicePanels() {
    const dev = cloudDevice();
    // Only the owner can arm or change settings (the API checks this too)
    const owned = Boolean(dev && dev.owned);
    show("armPanel", owned);
    show("settingsPanel", owned);
    show("viewNote", Boolean(dev) && !owned);
    if (!dev) {
        return;
    }
    document.getElementById("hSeen").textContent = dev.last_seen
        ? `${fmtTime(dev.last_seen)} (${dev.last_type})` : "never";
    document.getElementById("hMpg").textContent = dev.mpg_pred ? dev.mpg_pred.toFixed(1) : "–";
    if (!owned) {
        return;
    }
    const state = document.getElementById("armState");
    state.textContent = dev.armed ? "Armed" : "Off";
    state.className = `v arm-state${dev.armed ? " on" : ""}`;
    document.getElementById("armBtn").textContent = dev.armed ? "Disarm" : "Arm";

    // Settings: fill only while the user is not editing them
    if (!document.getElementById("settingsPanel").contains(document.activeElement)) {
        document.getElementById("setVehicle").value =
            dev.vehicle ? String(dev.vehicle.vehicle_id) : "";
        document.getElementById("setTank").value = dev.tank_gal_manual ?? "";
        document.getElementById("setThr").value = dev.low_range_thr_mi;
        document.getElementById("setTopic").placeholder =
            dev.alerts_on ? "on (saved, hidden)" : "off";
    }
}

/** Fills the setup form's vehicle list. */
function fillVehicleList() {
    const sel = document.getElementById("setVehicle");
    // "2008 Honda Fit Auto 5-spd", escaped for the option text
    const label = v => escapeHtml(`${v.year} ${v.make} ${v.model} ${v.trim}`);
    sel.innerHTML = '<option value="">Choose…</option>' + cloud.vehicles.map(v =>
        `<option value="${v.vehicle_id}">${label(v)}</option>`).join("");
}

/** Fills the alerts table. null means the alerts could not be loaded. */
function renderAlerts(alerts) {
    if (alerts === null) {
        setNote("alertNote", "Could not load alerts.", true);
        return;
    }
    document.getElementById("alertBody").innerHTML = alerts.map(a => `
        <tr class="${a.type === "theft" ? "t-theft-row" : ""}">
            <td>${fmtTime(a.ts)}</td>
            <td>${a.type === "theft" ? "Started while armed" : "Low range"}</td>
            <td>${a.notified ? "sent" : "not sent"}</td>
        </tr>`).join("");
    setNote("alertNote", alerts.length ? "" : "No alerts.", false);
}

/** Fills the device health table. null means it could not be loaded. */
function renderHealth(errors) {
    if (errors === null) {
        setNote("healthNote", "Could not load device health.", true);
        return;
    }
    document.getElementById("healthBody").innerHTML = errors.map(e => `
        <tr><td>${fmtTime(e.ts)}</td><td>${escapeHtml(e.what)}</td>` +
        `<td>${escapeHtml(e.module)} ${e.code}</td></tr>`).join("");
    setNote("healthNote", errors.length ? "Problems the device logged, newest first."
                                        : "No problems logged.", false);
}

// --- Actions ---

document.getElementById("linkBtn").addEventListener("click", async () => {
    const id = document.getElementById("linkId").value.trim().replace(/:/g, "");
    setNote("linkNote", "Opening…", false);
    try {
        try {
            await apiCall("POST", "devices", { device_id: id });
            document.getElementById("settingsPanel").open = true;
        } catch (e) {
            if (e.status !== 409) {
                throw e;
            }
            // Someone else has linked it: view it instead
            const { device } = await apiCall("GET", `devices/${encodeURIComponent(id)}`);
            localStorage.setItem(VIEWED_KEY, device.device_id);
            selectedDevice = device.device_id;
        }
        applyDevices(await loadDevices());
        setNote("linkNote", "", false);
        await cloudLoadDevice();
    } catch (e) {
        setNote("linkNote", e.message, true);
    }
});

document.getElementById("armBtn").addEventListener("click", async () => {
    const dev = cloudDevice();
    const btn = document.getElementById("armBtn");
    btn.disabled = true;
    try {
        const res = await apiCall("POST", `devices/${encodeURIComponent(dev.device_id)}/arm`,
                                  { armed: !dev.armed });
        dev.armed = res.armed;
        renderDevicePanels();
        setNote("armNote", res.sent_to_device ? ""
            : "Saved, but the device could not be told yet. It gets the change when it next" +
              " connects.", !res.sent_to_device);
    } catch (e) {
        setNote("armNote", e.message, true);
    } finally {
        btn.disabled = false;
    }
});

document.getElementById("newTopic").addEventListener("click", () => {
    // crypto.getRandomValues: unpredictable, unlike Math.random()
    const bytes = crypto.getRandomValues(new Uint8Array(TOPIC_RANDOM_CHARS));
    const random = Array.from(bytes, b => (b % 36).toString(36)).join("");
    document.getElementById("setTopic").value = `ghostriders-${random}`;
});

document.getElementById("saveSettings").addEventListener("click", async () => {
    const dev = cloudDevice();
    const body = {};
    const vehicle = document.getElementById("setVehicle").value;
    if (vehicle && Number(vehicle) !== (dev.vehicle && dev.vehicle.vehicle_id)) {
        body.vehicle_id = Number(vehicle);
    }
    const tank = document.getElementById("setTank").value;
    if ((tank === "" ? null : Number(tank)) !== dev.tank_gal_manual) {
        body.tank_gal_manual = tank === "" ? null : Number(tank);
    }
    const thr = Number(document.getElementById("setThr").value);
    if (thr !== dev.low_range_thr_mi) {
        body.low_range_thr_mi = thr;
    }
    const topic = document.getElementById("setTopic").value.trim();
    if (topic) {
        body.ntfy_topic = topic;
    }
    if (!Object.keys(body).length) {
        setNote("settingsNote", "Nothing changed.", false);
        return;
    }
    setNote("settingsNote", "Saving…", false);
    try {
        const res = await apiCall("PUT",
            `devices/${encodeURIComponent(dev.device_id)}/settings`, body);
        const failed = Object.entries(res.sent_to_device).filter(([, ok]) => !ok).map(([k]) => k);
        document.getElementById("setTopic").value = "";
        applyDevices(await loadDevices());
        setNote("settingsNote", failed.length
            ? "Saved. The device gets the change when it next connects." : "Saved.", false);
    } catch (e) {
        setNote("settingsNote", e.message, true);
    }
});

// The header's device picker also switches the cloud panels
document.getElementById("device").addEventListener("change", () => {
    if (cloud.on) {
        renderDevicePanels();
        cloudLoadDevice();
    }
});

cloudStart();
