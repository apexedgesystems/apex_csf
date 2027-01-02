# ==============================================================================
# Module: system_core_protocols_fieldbus_lin
# ==============================================================================

include(apex/All)
apex_module(system_core_protocols_fieldbus_lin)

# ------------------------------------------------------------------------------
# Sources
# ------------------------------------------------------------------------------

set(CPP_SOURCES "${SRC_DIR}/LinStatus.cpp" "${SRC_DIR}/LinController.cpp")

# ------------------------------------------------------------------------------
# Library
# ------------------------------------------------------------------------------

apex_add_library(
  NAME
  ${LIB_NAME}
  TYPE
  SHARED
  INC
  "${INC_DIR}"
  SRC
  ${CPP_SOURCES}
  DEPS_PUBLIC
  system_core_protocols_serial_uart
  utilities_checksums_crc
)

# ------------------------------------------------------------------------------
# Subdirectories
# ------------------------------------------------------------------------------

apex_add_test_subdirs()
