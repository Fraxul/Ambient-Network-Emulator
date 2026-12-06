# PlatformIO pre-build script: packs www/ into $BUILD_DIR/generated/WebAssets.cpp.
#
# PlatformIO compiles ESP-IDF projects from CMake's code model with its own build engine and never
# runs CMake custom commands, so the packer runs here on every build instead. It only rewrites the
# output when www/ changed, so an unchanged UI costs no recompilation. (src/CMakeLists.txt has the
# equivalent custom command for idf.py builds.)

Import("env")  # noqa: F821 (provided by SCons)

import os
import sys

project_dir = env.subst("$PROJECT_DIR")  # noqa: F821
sys.path.insert(0, os.path.join(project_dir, "tools"))

import pack_www  # noqa: E402

output_path = os.path.join(env.subst("$BUILD_DIR"), "generated", "WebAssets.cpp")  # noqa: F821
if pack_www.pack(os.path.join(project_dir, "www"), output_path):
    print("pack_www: wrote " + output_path)
