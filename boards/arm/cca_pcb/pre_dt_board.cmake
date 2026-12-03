# power, clock, acl and flash-controller share a unit address by design.
list(APPEND EXTRA_DTC_FLAGS "-Wno-unique_unit_address_if_enabled")
