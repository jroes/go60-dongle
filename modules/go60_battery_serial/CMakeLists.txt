if(CONFIG_GO60_BATTERY_SERIAL)
  zephyr_library()
  zephyr_library_sources(src/battery_serial.c)
  # ZMK's own headers (zmk/event_manager.h, zmk/events/...) live in the app.
  zephyr_library_include_directories(${APPLICATION_SOURCE_DIR}/include)
endif()
