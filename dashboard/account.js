/*
File:        account.js
Module:      dashboard
Description: Account features of the dashboard when it is served by Azure Static Web Apps with
             the dashboard API (cloud/functions/api.py), MS2 E9, E11, E15, plan G:
               - who is signed in, and Sign out
               - link the device by the ID on the in-car screen (E11)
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
*/

"use strict";

// Seconds between polls for new messages: one tel period (MS2 E1), so the map stays within
// E1's 30 s of the sample time.
const CLOUD_POLL_S = 10;

// Seconds between refreshes of trips, alerts and health. Our choice: the trips timer runs
// every 2 minutes, so faster gains nothing.
const CLOUD_LISTS_S = 60;

// Characters in a generated ntfy topic after the prefix: 24 base-36 characters is about 124
// bits, far too many to guess (our choice).
const TOPIC_RANDOM_CHARS = 24;

const cloud = {
    on: false,           // true once /api/me answered
    devices: [],         // from /api/me
    vehicles: [],        // from /api/vehicles
    trips: [],           // from /api/devices/{id}/trips, newest first
    lastTs: null,        // newest message time seen, Unix s, for ?since=
    pollTimer: null,
    listTimer: null,
};

/** Calls the dashboard API. Returns the parsed JSON; throws Error(message) on failure. */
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
        throw new Error(data.error || `HTTP ${res.status}`);
    }
    return data;
}

function show(id, on) {
    document.getElementById(id).hidden = !on;
}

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

// ---------------------------------------------------------------------------------------------
// Start-up
// ---------------------------------------------------------------------------------------------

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
    applyDevices(me.devices);
    if (cloud.devices.length) {
        await cloudLoadDevice();
    }
}

/** Shows the panels that fit the user's devices. */
function applyDevices(devices) {
    cloud.devices = devices;
    const has = devices.length > 0;
    show("linkPanel", !has);
    for (const id of ["armPanel", "alertsPanel", "healthPanel", "settingsPanel"]) {
        show(id, has);
    }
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

// ---------------------------------------------------------------------------------------------
// Live data
// ---------------------------------------------------------------------------------------------

/** Adds messages newer than the last poll to the map (E1). */
async function cloudPoll() {
    const dev = cloudDevice();
    if (!dev) {
        return;
    }
    const since = cloud.lastTs !== null ? `?since=${cloud.lastTs}` : "";
    try {
        const { messages } = await apiCall("GET", `devices/${encodeURIComponent(dev.device_id)}/messages${since}`);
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
    const [trips, alerts, health, me] = await Promise.allSettled([
        apiCall("GET", `${base}/trips`), apiCall("GET", `${base}/alerts`),
        apiCall("GET", `${base}/health`), apiCall("GET", "me"),
    ]);
    if (me.status === "fulfilled") {
        cloud.devices = me.value.devices;
    }
    if (trips.status === "fulfilled") {
        cloud.trips = trips.value.trips;
    }
    renderDevicePanels();
    renderAlerts(alerts.status === "fulfilled" ? alerts.value.alerts : null);
    renderHealth(health.status === "fulfilled" ? health.value.errors : null);
    render();
}

// ---------------------------------------------------------------------------------------------
// Trips from the database (replaces index.html's own trip splitting while signed in)
// ---------------------------------------------------------------------------------------------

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
    }
    // The picked trip's route, from the messages on the map (the last day of them)
    tripLine.setLatLngs(picked
        ? msgs.filter(m => m.t === "tel" && m.lat !== undefined && m.ts >= picked.start && m.ts <= picked.end)
              .map(m => [m.lat, m.lon])
        : []);

    document.getElementById("tripBody").innerHTML = trips.map(t => `
        <tr data-start="${t.start}" class="${t.start === selectedTripTs ? "sel" : ""}"
            title="${t.gallons !== null ? `${t.gallons.toFixed(3)} gal` : "no fuel data"}${t.mpg_pred_at_start ? ` · predicted ${t.mpg_pred_at_start.toFixed(1)} MPG` : ""}">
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
          ". A trip appears a few minutes after the engine is turned off. Click one to show its route."
        : "No trips yet. A trip appears a few minutes after the engine is turned off.";
};

// ---------------------------------------------------------------------------------------------
// Panels
// ---------------------------------------------------------------------------------------------

function renderDevicePanels() {
    const dev = cloudDevice();
    if (!dev) {
        return;
    }
    const state = document.getElementById("armState");
    state.textContent = dev.armed ? "Armed" : "Off";
    state.className = `v arm-state${dev.armed ? " on" : ""}`;
    document.getElementById("armBtn").textContent = dev.armed ? "Disarm" : "Arm";

    document.getElementById("hSeen").textContent = dev.last_seen
        ? `${fmtTime(dev.last_seen)} (${dev.last_type})` : "never";
    document.getElementById("hMpg").textContent = dev.mpg_pred ? dev.mpg_pred.toFixed(1) : "–";

    // Settings: fill only while the user is not editing them
    if (!document.getElementById("settingsPanel").contains(document.activeElement)) {
        document.getElementById("setVehicle").value = dev.vehicle ? String(dev.vehicle.vehicle_id) : "";
        document.getElementById("setTank").value = dev.tank_gal_manual ?? "";
        document.getElementById("setThr").value = dev.low_range_thr_mi;
        document.getElementById("setTopic").placeholder = dev.alerts_on ? "on (saved, hidden)" : "off";
    }
}

function fillVehicleList() {
    const sel = document.getElementById("setVehicle");
    sel.innerHTML = '<option value="">Choose…</option>' + cloud.vehicles.map(v =>
        `<option value="${v.vehicle_id}">${escapeHtml(`${v.year} ${v.make} ${v.model} ${v.trim}`)}</option>`).join("");
}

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

function renderHealth(errors) {
    if (errors === null) {
        setNote("healthNote", "Could not load device health.", true);
        return;
    }
    document.getElementById("healthBody").innerHTML = errors.map(e => `
        <tr><td>${fmtTime(e.ts)}</td><td>${escapeHtml(e.what)}</td><td>${escapeHtml(e.module)} ${e.code}</td></tr>`).join("");
    setNote("healthNote", errors.length ? "Problems the device logged, newest first."
                                        : "No problems logged.", false);
}

// ---------------------------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------------------------

document.getElementById("linkBtn").addEventListener("click", async () => {
    const id = document.getElementById("linkId").value.trim();
    setNote("linkNote", "Linking…", false);
    try {
        await apiCall("POST", "devices", { device_id: id });
        applyDevices((await apiCall("GET", "me")).devices);
        setNote("linkNote", "", false);
        document.getElementById("settingsPanel").open = true;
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
        const res = await apiCall("POST", `devices/${encodeURIComponent(dev.device_id)}/arm`, { armed: !dev.armed });
        dev.armed = res.armed;
        renderDevicePanels();
        setNote("armNote", res.sent_to_device ? ""
            : "Saved, but the device could not be told yet. It gets the change when it next connects.", !res.sent_to_device);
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
        const res = await apiCall("PUT", `devices/${encodeURIComponent(dev.device_id)}/settings`, body);
        const failed = Object.entries(res.sent_to_device).filter(([, ok]) => !ok).map(([k]) => k);
        document.getElementById("setTopic").value = "";
        applyDevices((await apiCall("GET", "me")).devices);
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
