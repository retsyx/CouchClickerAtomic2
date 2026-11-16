if(CONFIG_CCA_SCREENKEY)
  zephyr_library()
  zephyr_library_sources(src/screenkey/screenkey.c src/screenkey/face.c)
  zephyr_library_sources_ifdef(CONFIG_CCA_SCREENKEY_IMAGES
    src/screenkey/image_store.c
    src/screenkey/image_service.c
  )
endif()
