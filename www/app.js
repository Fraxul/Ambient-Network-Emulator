"use strict";

// Configuration page for the Flurry emulator. Talks to the JSON API in src/net/WebServer.h.

const kStatusPollMs = 4000;
const kAttemptPollMs = 1000;
const kScanPollMs = 1500;
const kRequestTimeoutMs = 5000;
const kOtherNetwork = "\u0000other"; // radio value for the "Other network" row

const $ = (id) => document.getElementById(id);

const state = {
  status: null,
  settings: null,
  networks: [],
  isScanning: false,
  selected: null, // SSID, kOtherNetwork, or null
  isAttemptRunning: false,
  hasEditedSettings: false,
};

async function api(path, options = {}) {
  // A timeout, because a phone can keep a dead connection open for minutes when the portal moves
  // to the home network's channel.
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), kRequestTimeoutMs);
  let response;
  try {
    response = await fetch(path, {
      cache: "no-store",
      ...options,
      headers: options.body ? { "Content-Type": "application/json" } : undefined,
      signal: controller.signal,
    });
  } finally {
    clearTimeout(timer);
  }
  let body = null;
  try {
    body = await response.json();
  } catch {
    // Not JSON (shouldn't happen).
  }
  if (!response.ok)
    throw new Error((body && body.error) || `HTTP ${response.status}`);
  return body;
}

function setMessage(element, text, kind = "") {
  element.textContent = text;
  element.className = "message" + (kind ? " " + kind : "");
}

function signalLevel(rssi) {
  if (rssi >= -55) return 4;
  if (rssi >= -67) return 3;
  if (rssi >= -78) return 2;
  return 1;
}

function formatUptime(seconds) {
  const days = Math.floor(seconds / 86400);
  const hours = Math.floor((seconds % 86400) / 3600);
  const minutes = Math.floor((seconds % 3600) / 60);
  if (days > 0) return `${days} d ${hours} h`;
  if (hours > 0) return `${hours} h ${minutes} min`;
  return `${minutes} min`;
}

function formatAgo(seconds) {
  return seconds < 60 ? "just now" : `${formatUptime(seconds)} ago`;
}

function describeWeather(weather, hasTimeSynced) {
  if (!weather.hasLocation && weather.isRunning) return "Enter your location below to get the weather.";
  if (!weather.isRunning) return hasTimeSynced ? "Weather is off." : "Weather starts once the clock is set.";
  if (!weather.hasForecast) return weather.lastError ? `No weather yet. ${weather.lastError}` : "Getting the forecast…";

  const place = weather.placeName ? ` for ${weather.placeName}` : "";
  const office = weather.forecastOffice ? ` (${weather.forecastOffice})` : "";
  let text = `Forecast${place} from the National Weather Service${office} fetched ${formatAgo(weather.secondsSinceForecast)}.`;
  if (weather.currentTemperatureF !== undefined) {
    text += ` Now ${weather.currentTemperatureF} °F`;
    if (weather.currentConditions) text += `, ${weather.currentConditions.toLowerCase()}`;
    text += ".";
  } else {
    text += " No current temperature: the hourly forecast is out of date.";
  }
  const high = weather.todayHighF !== undefined ? `${weather.todayHighF}°` : "–";
  const low = weather.todayLowF !== undefined ? `${weather.todayLowF}°` : "–";
  text += ` Today ${high} / ${low}.`;
  if (weather.lastError) text += ` The latest update failed: ${weather.lastError}`;
  return text;
}

// ---- Status ----

function renderStatus() {
  const status = state.status;
  if (!status) return;
  $("device-name").textContent = status.deviceName;

  const station = status.station;
  let summary;
  switch (station.state) {
    case "connected":
      summary = `Connected to “${station.ssid}” as ${station.address}.`;
      break;
    case "connecting":
      summary = `Connecting to “${station.ssid}”…`;
      break;
    case "waitingToRetry":
      summary = `Not connected to “${station.ssid}”; retrying.`;
      break;
    default:
      summary = "Not connected. Choose your network below.";
  }
  $("station-summary").textContent = summary;

  const time = status.time;
  if (time.hasSynced) {
    let text = `Clock set from ${time.server} ${formatAgo(time.secondsSinceSync)}.`;
    if (time.timeZone && time.isTimeZoneKnown)
      text += ` Time zone ${time.timeZone}, ${time.isDaylightSavingTime ? "daylight saving time" : "standard time"}.`;
    else if (time.timeZone)
      text += ` Time zone ${time.timeZone} has no daylight-saving rules here; the clock is told standard time.`;
    $("time-summary").textContent = text;
  } else {
    $("time-summary").textContent = `Waiting for the time from ${time.server}. Nothing is sent to the alarm clock until then.`;
  }
  $("weather-summary").textContent = describeWeather(status.weather, time.hasSynced);

  const footer = $("footer");
  footer.textContent = "";
  const parts = [`Firmware ${status.firmwareVersion}`, `up ${formatUptime(status.uptimeSeconds)}`];
  footer.append(parts.join(" · "));
  if (station.state === "connected") {
    footer.append(document.createElement("br"));
    const link = document.createElement("a");
    link.href = `http://${status.hostname}.local/`;
    link.textContent = `${status.hostname}.local`;
    footer.append("On your network: ", link, ` or ${station.address}`);
  }
}

async function refreshStatus() {
  try {
    state.status = await api("/api/status");
    renderStatus();
  } catch {
    // Transient; the next poll retries.
  }
}

// ---- Networks ----

function renderNetworks() {
  const list = $("network-list");
  const template = $("network-template");
  list.textContent = "";

  const rows = state.networks.map((network) => ({
    value: network.ssid,
    label: network.ssid,
    isSecure: network.isSecure,
    level: signalLevel(network.rssi),
  }));
  // The saved network stays selectable even when the scan didn't find it.
  const savedSSID = state.settings && state.settings.wifiSSID;
  if (savedSSID && !rows.some((row) => row.value === savedSSID))
    rows.push({ value: savedSSID, label: savedSSID, isSecure: state.settings.hasWiFiPassword, level: 0 });
  rows.push({ value: kOtherNetwork, label: "Other network…", isSecure: false, level: -1 });

  for (const row of rows) {
    const element = template.content.firstElementChild.cloneNode(true);
    const radio = element.querySelector("input");
    radio.value = row.value;
    radio.checked = row.value === state.selected;
    element.classList.toggle("selected", radio.checked);
    radio.addEventListener("change", () => selectNetwork(row.value));
    const name = element.querySelector(".network-name");
    name.textContent = row.label;
    if (row.value === kOtherNetwork) name.classList.add("other");
    element.querySelector(".lock").classList.toggle("hidden", !row.isSecure);
    const bars = element.querySelector(".bars");
    if (row.level < 0) bars.classList.add("hidden");
    else bars.dataset.level = row.level;
    list.append(element);
  }

  $("rescan").disabled = state.isScanning;
  $("scan-message").textContent = state.isScanning ? "Scanning for networks…" : state.networks.length === 0 ? "No networks found." : "";
}

function selectedNetworkInfo() {
  return state.networks.find((network) => network.ssid === state.selected);
}

function selectNetwork(value) {
  state.selected = value;
  for (const row of $("network-list").children) {
    const radio = row.querySelector("input");
    radio.checked = radio.value === value;
    row.classList.toggle("selected", radio.checked);
  }
  const isOther = value === kOtherNetwork;
  $("ssid-field").classList.toggle("hidden", !isOther);
  if (isOther) $("ssid").focus();

  // Hide the password for networks the scan saw as open.
  const network = selectedNetworkInfo();
  const isOpen = !!network && !network.isSecure;
  $("password-field").classList.toggle("hidden", isOpen);
  const password = $("password");
  password.value = "";
  const isSaved = state.settings && value === state.settings.wifiSSID && state.settings.hasWiFiPassword;
  password.placeholder = isSaved ? "Saved password" : "";
  if (!isOther && !isOpen && !isSaved) password.focus();
  updateConnectButton();
}

function chosenSSID() {
  if (state.selected === kOtherNetwork) return $("ssid").value.trim();
  return state.selected || "";
}

function updateConnectButton() {
  $("connect").disabled = state.isAttemptRunning || chosenSSID() === "";
}

async function refreshScan() {
  try {
    const scan = await api("/api/scan");
    state.networks = scan.networks;
    state.isScanning = scan.isScanning;
    renderNetworks();
    if (state.isScanning) setTimeout(refreshScan, kScanPollMs);
  } catch {
    setTimeout(refreshScan, kScanPollMs * 2);
  }
}

async function rescan() {
  state.isScanning = true;
  renderNetworks();
  try {
    await api("/api/scan", { method: "POST" });
  } catch {
    // The poll below reports the state either way.
  }
  setTimeout(refreshScan, kScanPollMs);
}

// ---- Connecting ----

async function connect(event) {
  event.preventDefault();
  const ssid = chosenSSID();
  if (!ssid) return;
  const body = { ssid };
  const network = selectedNetworkInfo();
  const password = $("password").value;
  const isSaved = state.settings && ssid === state.settings.wifiSSID && state.settings.hasWiFiPassword;
  if (network && !network.isSecure) body.password = "";
  else if (password !== "" || !isSaved) body.password = password; // omitted: keep the saved one

  const message = $("wifi-message");
  state.isAttemptRunning = true;
  updateConnectButton();
  setMessage(message, `Connecting to “${ssid}”…`);
  try {
    await api("/api/wifi", { method: "POST", body: JSON.stringify(body) });
  } catch (error) {
    state.isAttemptRunning = false;
    updateConnectButton();
    setMessage(message, error.message, "bad");
    return;
  }
  pollAttempt(ssid, 0);
}

async function pollAttempt(ssid, failedPolls) {
  const message = $("wifi-message");
  let status;
  try {
    status = await api("/api/status");
  } catch {
    // Joining the network moves the portal to the network's channel, which can drop this device
    // off the portal for a moment.
    if (failedPolls >= 5) {
      state.isAttemptRunning = false;
      updateConnectButton();
      const hostname = state.status ? state.status.hostname : "the Flurry";
      setMessage(message, `Lost contact with the Flurry. It may have joined “${ssid}”: reconnect to its setup network to check, or open http://${hostname}.local/ from that network.`, "bad");
      return;
    }
    setTimeout(() => pollAttempt(ssid, failedPolls + 1), kAttemptPollMs);
    return;
  }
  state.status = status;
  renderStatus();
  const attempt = status.attempt;
  if (attempt.result === "pending") {
    setTimeout(() => pollAttempt(ssid, 0), kAttemptPollMs);
    return;
  }
  state.isAttemptRunning = false;
  updateConnectButton();
  if (attempt.result === "succeeded") {
    let text = attempt.message;
    if (status.isPortalRequest)
      text += ` From “${ssid}”, this page is at http://${status.hostname}.local/ or http://${status.station.address}/. The setup network closes after a few minutes.`;
    setMessage(message, text, "good");
    $("password").value = "";
    $("password").placeholder = "Saved password";
    loadSettings();
  } else {
    setMessage(message, `Couldn’t connect to “${ssid}”: ${attempt.message}`, "bad");
  }
}

// ---- Time and location ----

function renderSettings() {
  const settings = state.settings;
  if (!settings || state.hasEditedSettings) return;
  $("ntp-server").value = settings.ntpServer;
  $("latitude").value = settings.latitude;
  $("longitude").value = settings.longitude;
}

async function loadSettings() {
  try {
    state.settings = await api("/api/settings");
    renderSettings();
    renderNetworks();
    if (state.selected === null && state.settings.wifiSSID) selectNetwork(state.settings.wifiSSID);
  } catch {
    setTimeout(loadSettings, 2000);
  }
}

async function saveSettings(event) {
  event.preventDefault();
  const message = $("settings-message");
  const body = {
    ntpServer: $("ntp-server").value.trim(),
    latitude: Number($("latitude").value),
    longitude: Number($("longitude").value),
  };
  $("save-settings").disabled = true;
  try {
    state.settings = await api("/api/settings", { method: "POST", body: JSON.stringify(body) });
    state.hasEditedSettings = false;
    renderSettings();
    setMessage(message, "Saved.", "good");
  } catch (error) {
    setMessage(message, error.message, "bad");
  } finally {
    $("save-settings").disabled = false;
  }
}

// ---- Setup ----

$("wifi-form").addEventListener("submit", connect);
$("settings-form").addEventListener("submit", saveSettings);
$("settings-form").addEventListener("input", () => {
  state.hasEditedSettings = true;
  setMessage($("settings-message"), "");
});
$("ssid").addEventListener("input", updateConnectButton);
$("rescan").addEventListener("click", rescan);
$("toggle-password").addEventListener("click", () => {
  const password = $("password");
  const isHidden = password.type === "password";
  password.type = isHidden ? "text" : "password";
  $("toggle-password").textContent = isHidden ? "Hide" : "Show";
});

renderNetworks();
refreshStatus();
loadSettings();
refreshScan();
setInterval(() => {
  if (!state.isAttemptRunning) refreshStatus();
}, kStatusPollMs);
