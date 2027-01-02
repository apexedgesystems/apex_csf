# ==============================================================================
# Development Tests: sim_electronics_algorithms_spice_ngspice
#
# Manual verification tests comparing device models against ngspice.
# ==============================================================================

include(apex/All)

# ------------------------------------------------------------------------------
# Test Sources
# ------------------------------------------------------------------------------

set(DEV_TEST_SOURCES
    MosfetLevel1Verification_dTest.cpp
    MosfetLevel2Verification_dTest.cpp
    MosfetLevel3Verification_dTest.cpp
    MosfetBsim3Verification_dTest.cpp
    MosfetChargeVerification_dTest.cpp
    DiodeSpiceVerification_dTest.cpp
    BjtSpiceVerification_dTest.cpp
    JfetSpiceVerification_dTest.cpp
)

# ------------------------------------------------------------------------------
# Test Target
# ------------------------------------------------------------------------------

apex_add_devtest(
  TARGET
  NgspiceVerification_Dev
  SOURCES
  ${DEV_TEST_SOURCES}
  LINK
  sim_electronics_algorithms_spice_ngspice
  sim_electronics_devices_nonlinear
  fmt::fmt
)
