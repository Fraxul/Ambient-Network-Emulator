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
    "common/UTCDateTime.cpp"
    "flex/FlexCodeword.cpp"
    "flex/FlexFrameBuilder.cpp"
    "flex/FlexFrameTime.cpp"
    "flex/FlexSampleEncoder.cpp"
    "flex/FlexTransmitter.cpp"
  INCLUDE_DIRS "."
  PRIV_REQUIRES esp_driver_gpio esp_driver_parlio esp_driver_usb_serial_jtag esp_timer vfs)
