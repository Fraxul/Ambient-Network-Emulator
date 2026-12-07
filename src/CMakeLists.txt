# The web UI in www/ is packed into a generated source file (tools/pack_www.py). Under PlatformIO,
# which never runs CMake custom commands, tools/pio_pack_www.py generates it before every build;
# the custom command at the end does the same for idf.py builds.
set(WWW_DIR "${CMAKE_SOURCE_DIR}/www")
set(WEB_ASSETS_SOURCE "${CMAKE_BINARY_DIR}/generated/WebAssets.cpp")

idf_component_register(
  SRCS
    "app_main.cpp"
    "SelfTest.cpp"
    "ambient/AmbientRecords.cpp"
    "ambient/BroadcastScheduler.cpp"
    "ambient/SyntheticWeather.cpp"
    "ambient/TimeSyncSource.cpp"
    "ambient/WeatherBroadcastSource.cpp"
    "ambient/WeatherTable.cpp"
    "common/JSONStreamParser.cpp"
    "common/USTimeZone.cpp"
    "common/UTCDateTime.cpp"
    "flex/FlexCodeword.cpp"
    "flex/FlexFrameBuilder.cpp"
    "flex/FlexFrameTime.cpp"
    "flex/FlexSampleEncoder.cpp"
    "flex/FlexTransmitter.cpp"
    "net/CaptiveDNSResponder.cpp"
    "net/CaptiveDNSServer.cpp"
    "net/FirmwareUpdater.cpp"
    "net/NTPClient.cpp"
    "net/SettingsStore.cpp"
    "net/WeatherClient.cpp"
    "net/WebServer.cpp"
    "net/WiFiManager.cpp"
    "weather/NWSConversion.cpp"
    "weather/NWSResponseParsers.cpp"
    "${WEB_ASSETS_SOURCE}"
  INCLUDE_DIRS "."
  PRIV_REQUIRES
    app_update
    bootloader_support
    esp_app_format
    esp_driver_gpio
    esp_driver_parlio
    esp_driver_usb_serial_jtag
    esp_event
    esp_http_client
    esp_http_server
    esp_netif
    esp_timer
    esp_wifi
    lwip
    mbedtls
    nvs_flash
    vfs)

# Not during ESP-IDF's early requirements scan, which runs this file in CMake script mode.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
  file(GLOB_RECURSE WWW_FILES CONFIGURE_DEPENDS "${WWW_DIR}/*")
  idf_build_get_property(python PYTHON)
  add_custom_command(
    OUTPUT "${WEB_ASSETS_SOURCE}"
    COMMAND "${python}" "${CMAKE_SOURCE_DIR}/tools/pack_www.py" "${WWW_DIR}" "${WEB_ASSETS_SOURCE}"
    DEPENDS ${WWW_FILES} "${CMAKE_SOURCE_DIR}/tools/pack_www.py"
    COMMENT "Packing www/"
    VERBATIM)
endif()
