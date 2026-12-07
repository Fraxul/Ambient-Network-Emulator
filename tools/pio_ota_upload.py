# PlatformIO post script: adds the "Upload over Wi-Fi" target (`pio run -t ota`; in VS Code under
# PlatformIO > Project Tasks > <env> > Custom). It builds firmware.bin, sends it to the device's
# POST /api/firmware (src/net/WebServer.h), and waits for the device to come back running it.
#
# The device is `custom_ota_host` in platformio.ini (a host name such as flurry-xxxx.local, or an IP
# address); the FLURRY_HOST environment variable overrides it.

Import("env")  # noqa: F821 (provided by SCons)

import http.client
import json
import os
import socket
import sys
import time

CHUNK_BYTES = 16 * 1024
REQUEST_TIMEOUT_S = 30  # the device may spend several seconds stopping the transmitter
RESTART_TIMEOUT_S = 120
CONFIRM_TIMEOUT_S = 90
POLL_INTERVAL_S = 2

# esp_image_header_t (24 bytes) + esp_image_segment_header_t (8), then esp_app_desc_t.
APP_DESC_OFFSET = 32
APP_DESC_MAGIC = 0xABCD5432


def read_app_desc(image):
    def text(offset, length):
        start = APP_DESC_OFFSET + offset
        return image[start:start + length].split(b"\0")[0].decode("ascii", "replace")

    if len(image) < APP_DESC_OFFSET + 256 or image[0] != 0xE9:
        return None
    if int.from_bytes(image[APP_DESC_OFFSET:APP_DESC_OFFSET + 4], "little") != APP_DESC_MAGIC:
        return None
    return {"version": text(16, 32), "project": text(48, 32), "time": text(80, 16), "date": text(96, 16)}


def get_status(address, host):
    connection = http.client.HTTPConnection(address, 80, timeout=5)
    try:
        connection.request("GET", "/api/status", headers={"Host": host})
        response = connection.getresponse()
        if response.status != 200:
            return None
        return json.loads(response.read())
    finally:
        connection.close()


def try_get_status(address, host):
    try:
        return get_status(address, host)
    except (OSError, ValueError, http.client.HTTPException):
        return None


def send_image(address, host, image):
    connection = http.client.HTTPConnection(address, 80, timeout=REQUEST_TIMEOUT_S)
    connection.putrequest("POST", "/api/firmware", skip_host=True)
    connection.putheader("Host", host)
    connection.putheader("Content-Type", "application/octet-stream")
    connection.putheader("Content-Length", str(len(image)))
    connection.endheaders()
    sent = 0
    last_percent = -1
    try:
        while sent < len(image):
            connection.send(image[sent:sent + CHUNK_BYTES])
            sent = min(sent + CHUNK_BYTES, len(image))
            percent = sent * 100 // len(image)
            if percent // 10 != last_percent // 10:
                print("  sent %3d%% (%d KB)" % (percent, sent // 1024))
                last_percent = percent
        print("  verifying...")
    except OSError as error:
        # The device answers early (and stops reading) when it rejects the image.
        print("  upload stopped: %s" % error)
    try:
        response = connection.getresponse()
        body = response.read()
    finally:
        connection.close()
    try:
        message = json.loads(body)
    except ValueError:
        message = {"error": body.decode("utf-8", "replace")}
    return response.status, message


def upload_over_wifi(target, source, env):
    host = os.environ.get("FLURRY_HOST") or env.GetProjectOption("custom_ota_host", "")
    if not host:
        sys.stderr.write("Set custom_ota_host in platformio.ini (or FLURRY_HOST) to the device's name or address.\n")
        return 1
    image_path = env.subst("$BUILD_DIR/${PROGNAME}.bin")
    with open(image_path, "rb") as f:
        image = f.read()
    description = read_app_desc(image)
    if description is None:
        sys.stderr.write("%s is not an ESP-IDF app image.\n" % image_path)
        return 1
    print("Image: %s, version %s, built %s %s, %d KB" % (description["project"], description["version"], description["date"], description["time"], len(image) // 1024))

    try:
        address = socket.getaddrinfo(host, 80, socket.AF_INET, socket.SOCK_STREAM)[0][4][0]
    except OSError as error:
        sys.stderr.write("Can't resolve %s: %s\n" % (host, error))
        return 1
    try:
        before_at = time.monotonic()
        before = get_status(address, host)
    except (OSError, ValueError, http.client.HTTPException) as error:
        sys.stderr.write("Can't reach %s (%s): %s\n" % (host, address, error))
        return 1
    if before is None:
        sys.stderr.write("%s (%s) didn't return its status.\n" % (host, address))
        return 1
    firmware = before.get("firmware", {})
    print("Device: %s at %s, running %s from %s" % (before.get("deviceName", host), address, firmware.get("version", "?"), firmware.get("partition", "?")))

    print("Uploading...")
    started = time.monotonic()
    status, message = send_image(address, host, image)
    if status != 200:
        sys.stderr.write("Update failed (HTTP %d): %s\n" % (status, message.get("error", message)))
        return 1
    print("Upload verified in %.1f s; the device is restarting." % (time.monotonic() - started))

    # Wait for the device to come back. It answers again once Wi-Fi is up.
    time.sleep(POLL_INTERVAL_S)
    deadline = time.monotonic() + RESTART_TIMEOUT_S
    after = None
    while time.monotonic() < deadline:
        after = try_get_status(address, host)
        # Restarted: the uptime is well below what it would be without a restart.
        expected_uptime = before.get("uptimeSeconds", 0) + (time.monotonic() - before_at)
        if after is not None and after.get("uptimeSeconds", expected_uptime) < expected_uptime - 10:
            break
        after = None
        time.sleep(POLL_INTERVAL_S)
    if after is None:
        sys.stderr.write("The device didn't come back within %d s.\n" % RESTART_TIMEOUT_S)
        return 1
    firmware = after.get("firmware", {})
    if firmware.get("version") != description["version"]:
        sys.stderr.write("The device restarted but runs %s from %s, not %s (rolled back?).\n" % (firmware.get("version", "?"), firmware.get("partition", "?"), description["version"]))
        return 1
    print("Running %s from %s." % (firmware["version"], firmware.get("partition", "?")))

    deadline = time.monotonic() + CONFIRM_TIMEOUT_S
    while firmware.get("isPendingVerify") and time.monotonic() < deadline:
        time.sleep(POLL_INTERVAL_S)
        status = try_get_status(address, host)
        if status is not None:
            firmware = status.get("firmware", {})
    if firmware.get("isPendingVerify"):
        sys.stderr.write("The new firmware hasn't confirmed itself yet; it rolls back if the device resets before it does.\n")
        return 1
    print("The new firmware confirmed itself. Done.")
    return 0


env.AddCustomTarget(  # noqa: F821
    name="ota",
    dependencies="$BUILD_DIR/${PROGNAME}.bin",
    actions=[upload_over_wifi],
    title="Upload over Wi-Fi",
    description="Build, then update the device at custom_ota_host over Wi-Fi",
)
