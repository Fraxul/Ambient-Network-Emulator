# PlatformIO pre-build script: keeps the firmware's version string (esp_app_desc_t::version, shown
# on the web page and checked after an over-the-air update) current.
#
# ESP-IDF takes the version from `git describe` when CMake configures the project, and PlatformIO
# reconfigures only when a CMakeLists.txt, sdkconfig or the framework changes. So the version of
# an incremental build lags behind the commits. This script remembers the version the build was
# configured with and, when `git describe` reports another one, deletes build.ninja, which makes
# PlatformIO reconfigure (and recompile the app description) in this build.

Import("env")  # noqa: F821 (provided by SCons)

import os
import subprocess

project_dir = env.subst("$PROJECT_DIR")  # noqa: F821
build_dir = env.subst("$BUILD_DIR")  # noqa: F821
stamp_path = os.path.join(build_dir, "project_version.txt")


def describe():
    try:
        result = subprocess.run(["git", "describe", "--always", "--tags", "--dirty"], cwd=project_dir, capture_output=True, text=True, check=True)
    except (OSError, subprocess.CalledProcessError):
        return None
    return result.stdout.strip() or None


version = describe()
if version is not None:
    try:
        with open(stamp_path, encoding="utf-8") as f:
            configured_version = f.read().strip()
    except OSError:
        configured_version = None
    if version != configured_version:
        ninja_path = os.path.join(build_dir, "build.ninja")
        if os.path.isfile(ninja_path):
            os.remove(ninja_path)
            print("project_version: %s -> %s; reconfiguring" % (configured_version or "unknown", version))
        os.makedirs(build_dir, exist_ok=True)
        with open(stamp_path, "w", encoding="utf-8") as f:
            f.write(version + "\n")
