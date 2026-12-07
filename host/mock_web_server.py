"""Serves www/ with a simulated device API, for working on the web UI without flashing.

Usage: python -I host/mock_web_server.py [--port 8000] [--portal | --client]

Then open http://localhost:8000/. The API follows src/net/WebServer.h:
- the scan takes two seconds and returns a fixed list of networks;
- POST /api/wifi takes three seconds; a password starting with "wrong" fails, anything else succeeds and is
  saved;
- the clock is set by NTP as soon as the station connects, and again whenever the NTP server changes;
- the forecast "arrives" three seconds after the clock is set or the location changes; a location
  outside the continental US gets the NWS's 404 error instead;
- POST /api/firmware checks the image like the device does (an ESP32-C6 app image of this project
  that fits the slot); a valid one "installs", the device is unreachable for RESTART_SECONDS, then
  runs the new version, pending verification for another CONFIRM_SECONDS;
- --client pretends the page was loaded from the home network instead of the portal.
"""

import argparse
import json
import mimetypes
import os
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

WWW_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "www")
SCAN_SECONDS = 2.0
ATTEMPT_SECONDS = 3.0
RESTART_SECONDS = 8.0
CONFIRM_SECONDS = 5.0
PROJECT_NAME = "ambient-network-emulator"
MAX_IMAGE_BYTES = 0x1C0000
ESP32C6_CHIP_ID = 13

NETWORKS = [
    {"ssid": "HomeNet", "rssi": -48, "channel": 6, "isSecure": True},
    {"ssid": "HomeNet-Guest", "rssi": -61, "channel": 6, "isSecure": False},
    {"ssid": "NETGEAR42", "rssi": -72, "channel": 11, "isSecure": True},
    {"ssid": "xfinitywifi", "rssi": -80, "channel": 1, "isSecure": False},
    {"ssid": "A network with a really quite long name", "rssi": -86, "channel": 3, "isSecure": True},
]


class Device:
    def __init__(self, is_portal_request):
        self.lock = threading.Lock()
        self.started_at = time.monotonic()
        self.is_portal_request = is_portal_request
        self.settings = {"wifiSSID": "", "wifiPassword": "", "ntpServer": "pool.ntp.org", "latitude": 0.0, "longitude": 0.0}
        self.station = {"state": "unconfigured", "ssid": ""}
        self.attempt = {"result": "none", "ssid": "", "message": ""}
        self.scan_done_at = self.started_at + SCAN_SECONDS
        self.attempt_done_at = None
        self.attempt_password = ""
        self.synced_at = None
        self.location_set_at = self.started_at
        self.firmware = {"version": "mock", "buildTime": "Dec  7 2026 12:00:00", "partition": "ota_0"}
        self.unreachable_until = 0.0
        self.confirmed_at = 0.0

    def update(self):
        now = time.monotonic()
        if self.station["state"] == "connected" and self.synced_at is None:
            self.synced_at = now
        if self.attempt_done_at is not None and now >= self.attempt_done_at:
            self.attempt_done_at = None
            ssid = self.attempt["ssid"]
            if self.attempt_password.startswith("wrong"):
                self.attempt.update(result="failed", message="Authentication failed; check the password.")
                saved = self.settings["wifiSSID"]
                self.station = {"state": "connected", "ssid": saved, "address": "192.168.1.57", "rssi": -52} if saved else {"state": "unconfigured", "ssid": ""}
            else:
                self.settings["wifiSSID"] = ssid
                self.settings["wifiPassword"] = self.attempt_password
                self.station = {"state": "connected", "ssid": ssid, "address": "192.168.1.57", "rssi": -52}
                self.attempt.update(result="succeeded", message="Connected as 192.168.1.57. Settings saved.")

    def status(self):
        return {
            "deviceName": "Flurry-3A7F",
            "hostname": "flurry-3a7f",
            "firmware": dict(self.firmware, projectName=PROJECT_NAME, isPendingVerify=time.monotonic() < self.confirmed_at,
                             isUpdating=False, maxImageBytes=MAX_IMAGE_BYTES),
            "uptimeSeconds": int(time.monotonic() - self.started_at),
            "isPortalRequest": self.is_portal_request,
            "portal": {"isActive": True, "ssid": "Flurry-3A7F", "address": "192.168.71.1", "clientCount": 1},
            "station": dict(self.station),
            "attempt": dict(self.attempt),
            "time": self.time_status(),
            "weather": self.weather_status(),
        }

    def weather_status(self):
        has_location = self.settings["latitude"] != 0 or self.settings["longitude"] != 0
        status = {"isRunning": self.synced_at is not None, "hasLocation": has_location, "placeName": "", "forecastOffice": "",
                  "hasForecast": False, "currentConditions": "", "lastError": ""}
        if not status["isRunning"] or not has_location:
            return status
        since = time.monotonic() - max(self.synced_at, self.location_set_at)
        if since < 3:
            return status
        if not (24 <= self.settings["latitude"] <= 50 and -125 <= self.settings["longitude"] <= -66):
            status["lastError"] = ("Location lookup failed: the National Weather Service has no forecast for this location (it "
                                   "covers the US only).")
            return status
        status.update(placeName="Mountain Top, PA", forecastOffice="BGM", hasForecast=True, secondsSinceForecast=int(since - 3),
                      currentTemperatureF=47, currentConditions="Rain Showers", todayLowF=43)
        return status

    def time_status(self):
        status = {"server": self.settings["ntpServer"], "hasSynced": self.synced_at is not None,
                  "timeZone": "America/New_York" if self.synced_at is not None else "", "isTimeZoneKnown": True,
                  "isDaylightSavingTime": False}
        if self.synced_at is not None:
            status["secondsSinceSync"] = int(time.monotonic() - self.synced_at)
        return status

    def public_settings(self):
        settings = {key: value for key, value in self.settings.items() if key != "wifiPassword"}
        settings["hasWiFiPassword"] = self.settings["wifiPassword"] != ""
        return settings


class Handler(BaseHTTPRequestHandler):
    device = None

    def log_message(self, format, *args):
        print("%s %s" % (self.command, self.path))

    def send_json(self, body, status=200):
        data = json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def read_json(self):
        length = int(self.headers.get("Content-Length", "0"))
        try:
            body = json.loads(self.rfile.read(length))
        except ValueError:
            return None
        return body if isinstance(body, dict) else None

    def is_restarting(self):
        if time.monotonic() < self.device.unreachable_until:
            self.close_connection = True  # as if the device were offline
            return True
        return False

    def install_firmware(self):
        device = self.device
        length = int(self.headers.get("Content-Length", "0"))
        image = self.rfile.read(length)
        time.sleep(2)  # writing the flash
        description_offset = 32
        if len(image) < description_offset + 256 or image[0] != 0xE9 or int.from_bytes(image[32:36], "little") != 0xABCD5432:
            return self.send_json({"error": "This isn't an ESP32 app image. Upload the build's firmware.bin (not bootloader.bin, partitions.bin, or a merged image)."}, 400)
        if int.from_bytes(image[12:14], "little") != ESP32C6_CHIP_ID:
            return self.send_json({"error": "This image is for a different ESP32 chip."}, 400)

        def text(offset, size):
            start = description_offset + offset
            return image[start:start + size].split(b"\0")[0].decode("ascii", "replace")

        if text(48, 32) != PROJECT_NAME:
            return self.send_json({"error": f"This image is for another project (\"{text(48, 32)}\"), not {PROJECT_NAME}."}, 400)
        if length > MAX_IMAGE_BYTES:
            return self.send_json({"error": "The file is larger than the 1792 KB firmware slot."}, 400)
        now = time.monotonic()
        with device.lock:
            device.firmware = {"version": text(16, 32), "buildTime": f"{text(96, 16)} {text(80, 16)}",
                               "partition": "ota_1" if device.firmware["partition"] == "ota_0" else "ota_0"}
            device.unreachable_until = now + RESTART_SECONDS
            device.confirmed_at = now + RESTART_SECONDS + CONFIRM_SECONDS
            device.started_at = now + RESTART_SECONDS
        return self.send_json({"result": "restarting"})

    def do_GET(self):
        path = self.path.split("?")[0]
        device = self.device
        if path.startswith("/api/") and self.is_restarting():
            return
        with device.lock:
            device.update()
            if path == "/api/status":
                return self.send_json(device.status())
            if path == "/api/settings":
                return self.send_json(device.public_settings())
            if path == "/api/scan":
                is_scanning = time.monotonic() < device.scan_done_at
                return self.send_json({"isScanning": is_scanning, "networks": [] if is_scanning and device.scan_done_at - device.started_at <= SCAN_SECONDS else NETWORKS})
        if path == "/":
            path = "/index.html"
        file_path = os.path.normpath(os.path.join(WWW_DIR, path.lstrip("/")))
        if not file_path.startswith(os.path.normpath(WWW_DIR)) or not os.path.isfile(file_path):
            self.send_error(404)
            return
        with open(file_path, "rb") as f:
            data = f.read()
        self.send_response(200)
        self.send_header("Content-Type", mimetypes.guess_type(file_path)[0] or "application/octet-stream")
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_POST(self):
        path = self.path.split("?")[0]
        device = self.device
        if self.is_restarting():
            return
        if path == "/api/firmware":
            return self.install_firmware()
        with device.lock:
            device.update()
            if path == "/api/scan":
                device.scan_done_at = time.monotonic() + SCAN_SECONDS
                return self.send_json({"isScanning": True}, 202)
            body = self.read_json()
            if body is None:
                return self.send_json({"error": "The request body is not a JSON object."}, 400)
            if path == "/api/settings":
                if "ntpServer" in body:
                    if not isinstance(body["ntpServer"], str) or not body["ntpServer"].strip():
                        return self.send_json({"error": "The NTP server must be a host name or IP address."}, 400)
                    if body["ntpServer"].strip() != device.settings["ntpServer"] and device.station["state"] == "connected":
                        device.synced_at = time.monotonic()
                    device.settings["ntpServer"] = body["ntpServer"].strip()
                for key, limit in (("latitude", 90), ("longitude", 180)):
                    if key in body:
                        value = body[key]
                        if not isinstance(value, (int, float)) or abs(value) > limit:
                            return self.send_json({"error": f"{key.title()} must be a number from -{limit} to {limit}."}, 400)
                        if round(value, 6) != device.settings[key]:
                            device.location_set_at = time.monotonic()
                        device.settings[key] = round(value, 6)
                return self.send_json(device.public_settings())
            if path == "/api/wifi":
                ssid = body.get("ssid")
                if not isinstance(ssid, str) or not 1 <= len(ssid.encode()) <= 32:
                    return self.send_json({"error": "The network name must be 1 to 32 bytes long."}, 400)
                password = body.get("password")
                if password is None:
                    password = device.settings["wifiPassword"] if ssid == device.settings["wifiSSID"] else ""
                if password and not 8 <= len(password) <= 64:
                    return self.send_json({"error": "The password must be 8 to 63 characters (or 64 hex digits), or empty for an open network."}, 400)
                device.attempt = {"result": "pending", "ssid": ssid, "message": "Connecting…"}
                device.attempt_password = password
                device.attempt_done_at = time.monotonic() + ATTEMPT_SECONDS
                device.station = {"state": "connecting", "ssid": ssid}
                return self.send_json({"result": "pending"}, 202)
        self.send_error(404)


def main():
    parser = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    parser.add_argument("--port", type=int, default=8000)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--portal", action="store_true", help="page loaded from the setup portal (default)")
    mode.add_argument("--client", action="store_true", help="page loaded from the home network")
    args = parser.parse_args()
    Handler.device = Device(is_portal_request=not args.client)
    server = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    print(f"Serving {os.path.normpath(WWW_DIR)} on http://localhost:{args.port}/")
    server.serve_forever()


if __name__ == "__main__":
    main()
