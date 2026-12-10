if(CONFIG_CCA_SCREENKEY OR CONFIG_CCA_MOTION OR CONFIG_CCA_IS31FL3746A)
  zephyr_library()
  # ZMK headers (event manager).
  zephyr_library_include_directories(${APPLICATION_SOURCE_DIR}/include)
  zephyr_library_sources_ifdef(CONFIG_CCA_SCREENKEY
    src/screenkey/screenkey.c
    src/screenkey/face.c
  )
  zephyr_library_sources_ifdef(CONFIG_CCA_SCREENKEY_IMAGES
    src/screenkey/image_store.c
    src/screenkey/image_service.c
  )
  zephyr_library_sources_ifdef(CONFIG_CCA_IS31FL3746A
    src/led/is31fl3746a.c
  )
  zephyr_library_sources_ifdef(CONFIG_CCA_MOTION
    src/motion/motion.c
    src/motion/bma400/bma400.c
  )
endif()
