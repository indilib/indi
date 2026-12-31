INCLUDE_DIRECTORIES( ${INDI_INCLUDE_DIR} )
INCLUDE_DIRECTORIES( "../../drivers/ccd" )

ADD_EXECUTABLE(test_ccd_simulator
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/ccd/sky_renderer.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/ccd/ccd_simulator.cpp"
    test_ccd_simulator.cpp
)

TARGET_LINK_LIBRARIES(test_ccd_simulator
    indidriver
    ${GTEST_BOTH_LIBRARIES}
    ${GMOCK_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)

ADD_TEST(test_ccd_simulator test_ccd_simulator)

ADD_EXECUTABLE(test_guide_simulator
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/ccd/sky_renderer.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/ccd/guide_simulator.cpp"
    test_guide_simulator.cpp
)

TARGET_LINK_LIBRARIES(test_guide_simulator
    indidriver
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)

ADD_TEST(test_guide_simulator test_guide_simulator)

ADD_EXECUTABLE(test_stream_recording
    test_stream_recording.cpp
)

TARGET_LINK_LIBRARIES(test_stream_recording
    indidriver
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)

ADD_TEST(test_stream_recording test_stream_recording)

# LX200 connection check (ACK) against fake devices on pseudo terminals (openpty).
IF(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    ADD_EXECUTABLE(test_lx200_connection
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/lx200driver.cpp"
        test_lx200_connection.cpp
    )
    TARGET_LINK_LIBRARIES(test_lx200_connection
        indidriver
        util
        ${GTEST_BOTH_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
    )
    ADD_TEST(test_lx200_connection test_lx200_connection)
ENDIF()

ADD_EXECUTABLE(test_telescope_simulator
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/telescope_simulator.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/scopesim_helper.cpp"
    test_telescope_simulator.cpp
)
TARGET_LINK_LIBRARIES(test_telescope_simulator
    AlignmentDriver
    indidriver
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_telescope_simulator test_telescope_simulator)

ADD_EXECUTABLE(test_telescope_parking
    test_telescope_parking.cpp
)
TARGET_LINK_LIBRARIES(test_telescope_parking
    indidriver
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_telescope_parking test_telescope_parking)

ADD_EXECUTABLE(test_first_client_config
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/focuser/focus_simulator.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/weather/weatherwatcher.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/weather/aagsolo.cpp"
    test_first_client_config.cpp
)
TARGET_LINK_LIBRARIES(test_first_client_config
    indidriver
    ${CURL}
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_first_client_config test_first_client_config)

ADD_EXECUTABLE(test_dome_shutter_park_policy
    test_dome_shutter_park_policy.cpp
)
TARGET_LINK_LIBRARIES(test_dome_shutter_park_policy
    indidriver
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_dome_shutter_park_policy test_dome_shutter_park_policy)

ADD_EXECUTABLE(test_ccd_rotator_steps
    test_ccd_rotator_steps.cpp
)
TARGET_LINK_LIBRARIES(test_ccd_rotator_steps
    indidriver
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_ccd_rotator_steps test_ccd_rotator_steps)

ADD_EXECUTABLE(test_power_interface
    test_power_interface.cpp
)
TARGET_LINK_LIBRARIES(test_power_interface
    indidriver
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_power_interface test_power_interface)

ADD_EXECUTABLE(test_connection_serial
    test_connection_serial.cpp
)
TARGET_LINK_LIBRARIES(test_connection_serial
    indidriver
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
# The pty lifecycle tests are built on Linux only, like the other pty tests here.
# They call openpty(), which glibc before 2.34 keeps in libutil.
IF(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    TARGET_LINK_LIBRARIES(test_connection_serial util)
ENDIF()
ADD_TEST(test_connection_serial test_connection_serial)

# Stable port names use a fake /dev + /sys tree, the auto search fake devices on pseudo terminals (openpty).
IF(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    ADD_EXECUTABLE(test_serial_port_names
        test_serial_port_names.cpp
    )
    TARGET_LINK_LIBRARIES(test_serial_port_names
        indidriver
        util
        ${GTEST_BOTH_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
    )
    ADD_TEST(test_serial_port_names test_serial_port_names)
ENDIF()

# The OnStep driver lives in indi_lx200generic, whose loader references every LX200 driver.
SET(LX200GENERIC_SOURCES
    lx200driver.cpp lx200autostar.cpp lx200_16.cpp lx200gps.cpp lx200generic.cpp lx200telescope.cpp
    lx200classic.cpp lx200gemini.cpp lx200zeq25.cpp lx200am5.cpp lx200gotonova.cpp lx200pulsar2.cpp
    lx200apdriver.cpp lx200ap_v2.cpp lx200ap_gtocp2.cpp lx200fs2.cpp lx200ss2000pc.cpp lx200_OnStep.cpp
    lx200_OpenAstroTech.cpp lx200_pegasus_nyx101.cpp lx200_10micron.cpp ioptronHC8406.cpp eq500x.cpp
    lx200_esp32go.cpp toup_sh20.cpp lx200_proxisky.cpp)
LIST(TRANSFORM LX200GENERIC_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/")
ADD_EXECUTABLE(test_lx200_onstep
    ${LX200GENERIC_SOURCES}
    test_lx200_onstep.cpp
)
IF(NOT CMAKE_SYSTEM_NAME MATCHES "OpenBSD|FreeBSD|Darwin")
    TARGET_COMPILE_DEFINITIONS(test_lx200_onstep PRIVATE -D_XOPEN_SOURCE=600 -D_POSIX_C_SOURCE=200809L)
ENDIF()
TARGET_LINK_LIBRARIES(test_lx200_onstep
    indidriver
    util
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_lx200_onstep test_lx200_onstep)

# When mount drivers report the end of a park, against fake mounts on pseudo terminals.
IF(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    ADD_EXECUTABLE(test_mount_park_completion
        ${LX200GENERIC_SOURCES}
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/mxhd_serial.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/mxhd_telescope.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/synscandriver.cpp"
        test_mount_park_completion.cpp
    )
    TARGET_COMPILE_DEFINITIONS(test_mount_park_completion PRIVATE -D_XOPEN_SOURCE=600 -D_POSIX_C_SOURCE=200809L)
    TARGET_LINK_LIBRARIES(test_mount_park_completion
        indidriver
        util
        ${GTEST_BOTH_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
    )
    ADD_TEST(test_mount_park_completion test_mount_park_completion)
ENDIF()

# Commands that mount drivers handle themselves must not override a park, against fake mounts on pseudo terminals.
IF(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    SET(PARK_OVERRIDE_SOURCES
        astrotrac.cpp crux_mount.cpp ieqprolegacydriver.cpp ieqprolegacy.cpp planewave_mount.cpp synscandriver.cpp)
    LIST(TRANSFORM PARK_OVERRIDE_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/")
    ADD_EXECUTABLE(test_mount_park_override
        ${LX200GENERIC_SOURCES}
        ${PARK_OVERRIDE_SOURCES}
        test_mount_park_override.cpp
    )
    TARGET_COMPILE_DEFINITIONS(test_mount_park_override PRIVATE -D_XOPEN_SOURCE=600 -D_POSIX_C_SOURCE=200809L)
    TARGET_LINK_LIBRARIES(test_mount_park_override
        AlignmentDriver
        indidriver
        util
        ${HTTPLIB_LIBRARY}
        ${GTEST_BOTH_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
    )
    ADD_TEST(test_mount_park_override test_mount_park_override)
ENDIF()

# The Losmandy Gemini driver lives in indi_lx200generic as well.
ADD_EXECUTABLE(test_lx200_gemini
    ${LX200GENERIC_SOURCES}
    test_lx200_gemini.cpp
)
IF(NOT CMAKE_SYSTEM_NAME MATCHES "OpenBSD|FreeBSD|Darwin")
    TARGET_COMPILE_DEFINITIONS(test_lx200_gemini PRIVATE -D_XOPEN_SOURCE=600 -D_POSIX_C_SOURCE=200809L)
ENDIF()
TARGET_LINK_LIBRARIES(test_lx200_gemini
    indidriver
    util
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_lx200_gemini test_lx200_gemini)

# The Pegasus NYX-101 driver lives in indi_lx200generic as well.
ADD_EXECUTABLE(test_lx200_pegasus_nyx101
    ${LX200GENERIC_SOURCES}
    test_lx200_pegasus_nyx101.cpp
)
IF(NOT CMAKE_SYSTEM_NAME MATCHES "OpenBSD|FreeBSD|Darwin")
    TARGET_COMPILE_DEFINITIONS(test_lx200_pegasus_nyx101 PRIVATE -D_XOPEN_SOURCE=600 -D_POSIX_C_SOURCE=200809L)
ENDIF()
TARGET_LINK_LIBRARIES(test_lx200_pegasus_nyx101
    indidriver
    util
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_lx200_pegasus_nyx101 test_lx200_pegasus_nyx101)

ADD_EXECUTABLE(test_lx200_coordinates
    ${LX200GENERIC_SOURCES}
    test_lx200_coordinates.cpp
)
IF(NOT CMAKE_SYSTEM_NAME MATCHES "OpenBSD|FreeBSD|Darwin")
    TARGET_COMPILE_DEFINITIONS(test_lx200_coordinates PRIVATE -D_XOPEN_SOURCE=600 -D_POSIX_C_SOURCE=200809L)
ENDIF()
TARGET_LINK_LIBRARIES(test_lx200_coordinates
    indidriver
    util
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_lx200_coordinates test_lx200_coordinates)

# Mount drivers outside indi_lx200generic
SET(MOUNT_COORDINATES_SOURCES
    rainbow.cpp lx200driver.cpp crux_mount.cpp)
LIST(TRANSFORM MOUNT_COORDINATES_SOURCES PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/")
ADD_EXECUTABLE(test_mount_coordinates
    ${MOUNT_COORDINATES_SOURCES}
    test_mount_coordinates.cpp
)
# Like indi_rainbow_telescope, but not on FreeBSD and macOS, where _XOPEN_SOURCE hides cfmakeraw() and mkdtemp()
IF(NOT CMAKE_SYSTEM_NAME MATCHES "OpenBSD|FreeBSD|Darwin")
    TARGET_COMPILE_DEFINITIONS(test_mount_coordinates PRIVATE _XOPEN_SOURCE=700)
ENDIF()
TARGET_LINK_LIBRARIES(test_mount_coordinates
    indidriver
    util
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_mount_coordinates test_mount_coordinates)

ADD_EXECUTABLE(test_pmc8_coords
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/pmc8driver.cpp"
    test_pmc8_coords.cpp
)
TARGET_LINK_LIBRARIES(test_pmc8_coords
    indidriver
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_pmc8_coords test_pmc8_coords)

# A goto waiting for its retry must not override a park, against a fake mount on a pseudo terminal (openpty).
IF(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    ADD_EXECUTABLE(test_pmc8_park
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/pmc8driver.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/pmc8.cpp"
        test_pmc8_park.cpp
    )
    TARGET_LINK_LIBRARIES(test_pmc8_park
        indidriver
        util
        ${GTEST_BOTH_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
    )
    ADD_TEST(test_pmc8_park test_pmc8_park)
ENDIF()

# Paramount timed guide pulses against a fake TheSky TCP server on a pseudo terminal (openpty).
IF(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    ADD_EXECUTABLE(test_paramount
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/paramount.cpp"
        test_paramount.cpp
    )
    TARGET_LINK_LIBRARIES(test_paramount
        indidriver
        util
        ${GTEST_BOTH_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
    )
    ADD_TEST(test_paramount test_paramount)
ENDIF()

# SynScan "set current position as park" against a fake hand controller on a pseudo terminal (openpty).
IF(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    ADD_EXECUTABLE(test_synscan_park
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/synscandriver.cpp"
        test_synscan_park.cpp
    )
    TARGET_LINK_LIBRARIES(test_synscan_park
        indidriver
        util
        ${GTEST_BOTH_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
    )
    ADD_TEST(test_synscan_park test_synscan_park)
ENDIF()

# Celestron GPS custom tracking against a fake hand controller on a pseudo terminal (openpty).
IF(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    ADD_EXECUTABLE(test_celestron_gps
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/celestrongps.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/celestrondriver.cpp"
        test_celestron_gps.cpp
    )
    TARGET_LINK_LIBRARIES(test_celestron_gps
        indidriver
        util
        ${GTEST_BOTH_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
    )
    ADD_TEST(test_celestron_gps test_celestron_gps)
ENDIF()

# Excalibur handshake against fake devices on pseudo terminals (openpty).
IF(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    ADD_EXECUTABLE(test_excalibur
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/auxiliary/Excalibur.cpp"
        test_excalibur.cpp
    )
    TARGET_LINK_LIBRARIES(test_excalibur
        indidriver
        util
        ${GTEST_BOTH_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
    )
    ADD_TEST(test_excalibur test_excalibur)
ENDIF()

ADD_EXECUTABLE(test_pegasus_flatmaster_neo
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/auxiliary/pegasus_flatmaster_neo.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/auxiliary/pegasus_wifi.cpp"
    test_pegasus_flatmaster_neo.cpp
)
TARGET_LINK_LIBRARIES(test_pegasus_flatmaster_neo
    indidriver
    util
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_pegasus_flatmaster_neo test_pegasus_flatmaster_neo)

ADD_EXECUTABLE(test_seestar_ccd
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/ccd/indi_seestar_ccd.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/ccd/indi_alpaca_ccd.cpp"
    test_seestar_ccd.cpp
)
TARGET_COMPILE_DEFINITIONS(test_seestar_ccd PRIVATE INDI_ALPACA_CCD_NO_INSTANCE)
TARGET_LINK_LIBRARIES(test_seestar_ccd
    indidriver
    ${HTTPLIB_LIBRARY}
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_seestar_ccd test_seestar_ccd)
# Pegasus Ultimate Powerbox against a fake UPB v2 on a pseudo terminal (openpty).
ADD_EXECUTABLE(test_pegasus_upb
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/power/pegasus_upb.cpp"
    test_pegasus_upb.cpp
)
TARGET_LINK_LIBRARIES(test_pegasus_upb
    indidriver
    util
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_pegasus_upb test_pegasus_upb)

# Pegasus Ultimate Powerbox v3 against a fake UPBv3 on a pseudo terminal (openpty).
ADD_EXECUTABLE(test_pegasus_upb3
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/power/pegasus_upb3.cpp"
    test_pegasus_upb3.cpp
)
TARGET_LINK_LIBRARIES(test_pegasus_upb3
    indidriver
    util
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_pegasus_upb3 test_pegasus_upb3)

ADD_EXECUTABLE(test_alpaca_telescope
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/indi_alpaca_telescope.cpp"
    test_alpaca_telescope.cpp
)
TARGET_LINK_LIBRARIES(test_alpaca_telescope
    indidriver
    ${HTTPLIB_LIBRARY}
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_alpaca_telescope test_alpaca_telescope)

# INDI Alpaca Server bridge against a fake INDI server on 127.0.0.1.
SET(ALPACA_BRIDGE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/alpaca")
ADD_EXECUTABLE(test_alpaca_bridge
    "${ALPACA_BRIDGE_DIR}/alpaca_client.cpp"
    "${ALPACA_BRIDGE_DIR}/device_manager.cpp"
    "${ALPACA_BRIDGE_DIR}/bridges/telescope_bridge_base.cpp"
    "${ALPACA_BRIDGE_DIR}/bridges/telescope_bridge_handlers.cpp"
    "${ALPACA_BRIDGE_DIR}/bridges/camera_bridge_base.cpp"
    "${ALPACA_BRIDGE_DIR}/bridges/camera_bridge_handlers.cpp"
    "${ALPACA_BRIDGE_DIR}/bridges/focuser_bridge.cpp"
    test_alpaca_bridge.cpp
)
TARGET_INCLUDE_DIRECTORIES(test_alpaca_bridge PRIVATE "${ALPACA_BRIDGE_DIR}")
TARGET_LINK_LIBRARIES(test_alpaca_bridge
    indidriver
    indiclient
    ${HTTPLIB_LIBRARY}
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_alpaca_bridge test_alpaca_bridge)

# indi_alpaca_server Management API replies, checked against the ASCOM Alpaca Management API.
ADD_EXECUTABLE(test_alpaca_server_management
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/alpaca/device_manager.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/alpaca/alpaca_client.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/alpaca/bridges/telescope_bridge_base.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/alpaca/bridges/telescope_bridge_handlers.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/alpaca/bridges/camera_bridge_base.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/alpaca/bridges/camera_bridge_handlers.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/alpaca/bridges/focuser_bridge.cpp"
    test_alpaca_server_management.cpp
)
TARGET_INCLUDE_DIRECTORIES(test_alpaca_server_management PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/alpaca")
TARGET_LINK_LIBRARIES(test_alpaca_server_management
    indidriver
    indiclient
    ${HTTPLIB_LIBRARY}
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_alpaca_server_management test_alpaca_server_management)

ADD_EXECUTABLE(test_avalon_upas
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/auxiliary/avalon_upas.cpp"
    test_avalon_upas.cpp
)
TARGET_LINK_LIBRARIES(test_avalon_upas
    indidriver
    util
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_avalon_upas test_avalon_upas)

ADD_EXECUTABLE(test_mlastro_rpa
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/auxiliary/mlastro_rpa.cpp"
    test_mlastro_rpa.cpp
)
TARGET_LINK_LIBRARIES(test_mlastro_rpa
    indidriver
    util
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_mlastro_rpa test_mlastro_rpa)

# The EFA test emulates the RTS/CTS lines on a pseudo terminal through Linux ioctl calls.
IF(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    ADD_EXECUTABLE(test_planewave_efa
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/focuser/planewave_efa.cpp"
        test_planewave_efa.cpp
    )
    TARGET_LINK_LIBRARIES(test_planewave_efa
        indidriver
        util
        ${GTEST_BOTH_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
    )
    ADD_TEST(test_planewave_efa test_planewave_efa)
ENDIF()

# Wanderer ETA M54 handshake against fake devices on pseudo terminals (openpty).
IF(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    ADD_EXECUTABLE(test_wanderer_eta
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/auxiliary/wanderer_eta.cpp"
        test_wanderer_eta.cpp
    )
    TARGET_LINK_LIBRARIES(test_wanderer_eta
        indidriver
        util
        ${GTEST_BOTH_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
    )
    ADD_TEST(test_wanderer_eta test_wanderer_eta)
ENDIF()

# WandererCover V5 Basic against a fake cover on a pseudo terminal (openpty).
IF(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    ADD_EXECUTABLE(test_wanderer_cover_v5_basic
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/auxiliary/wanderer_cover_v5_basic.cpp"
        test_wanderer_cover_v5_basic.cpp
    )
    TARGET_LINK_LIBRARIES(test_wanderer_cover_v5_basic
        indidriver
        util
        ${GTEST_BOTH_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
    )
    ADD_TEST(test_wanderer_cover_v5_basic test_wanderer_cover_v5_basic)
ENDIF()

# Sunobserver eADC against a fake eADC on a pseudo terminal (openpty).
IF(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    ADD_EXECUTABLE(test_sunobserver_eadc
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/auxiliary/sunobserver_eadc.cpp"
        test_sunobserver_eadc.cpp
    )
    TARGET_LINK_LIBRARIES(test_sunobserver_eadc
        indidriver
        util
        ${GTEST_BOTH_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
    )
    ADD_TEST(test_sunobserver_eadc test_sunobserver_eadc)
ENDIF()

# PrimaLuceLab Esatto and Esatto Arco against a fake device on a pseudo terminal (openpty).
ADD_EXECUTABLE(test_primaluca_esatto_arco
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/focuser/primalucacommandset.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/focuser/esatto.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/focuser/esattoarco.cpp"
    test_primaluca_esatto_arco.cpp
)
TARGET_LINK_LIBRARIES(test_primaluca_esatto_arco
    indidriver
    util
    ${JSONLIB}
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_primaluca_esatto_arco test_primaluca_esatto_arco)

# NexDome Beaver sync and motor power against a fake controller on a pseudo terminal (openpty).
IF(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    ADD_EXECUTABLE(test_nexdome_beaver
        "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/dome/nexdome_beaver.cpp"
        test_nexdome_beaver.cpp
    )
    TARGET_LINK_LIBRARIES(test_nexdome_beaver
        indidriver
        util
        ${GTEST_BOTH_LIBRARIES}
        ${CMAKE_THREAD_LIBS_INIT}
    )
    ADD_TEST(test_nexdome_beaver test_nexdome_beaver)
ENDIF()

# Wheelly filter wheel: unsolicited events reach the log at most once a minute per kind, and a verdict is said with its own error (fake Wheelly on a pty).
ADD_EXECUTABLE(test_wheelly
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/filter_wheel/wheelly/wheelly.cpp"
    test_wheelly.cpp
)
TARGET_INCLUDE_DIRECTORIES(test_wheelly PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/filter_wheel/wheelly"
    "${CMAKE_BINARY_DIR}/drivers/filter_wheel/wheelly"
)
TARGET_LINK_LIBRARIES(test_wheelly
    indidriver
    util
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_wheelly test_wheelly)

# Astrometric ATCS. The protocol tests do not link the INDI driver.
ADD_EXECUTABLE(test_atcs
    test_atcs_format.cpp
    test_atcs_session.cpp
    test_atcs_align.cpp
    test_atcs_settings_file.cpp
    test_atcs_atcp.cpp
    test_atcs_weather.cpp
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/atcl_format.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/atcl_session.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/atcl_settings_file.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/atcl_transport.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/atcl_atcp.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/atcl_weather.cpp"
)
TARGET_INCLUDE_DIRECTORIES(test_atcs PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope"
)
TARGET_LINK_LIBRARIES(test_atcs
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
ADD_TEST(test_atcs test_atcs)
ADD_TEST(atcs_forbidden_commands
    python3 "${CMAKE_CURRENT_SOURCE_DIR}/atcs_check_forbidden.py"
    "${CMAKE_SOURCE_DIR}/drivers/telescope")

# The driver itself, against a fake controller on a pseudo terminal.
ADD_EXECUTABLE(test_atcs_driver
    test_atcs_driver.cpp
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/atcs_driver.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/atcl_atcp.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/atcl_format.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/atcl_session.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/atcl_settings_file.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/atcl_transport.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope/atcl_weather.cpp"
)
TARGET_INCLUDE_DIRECTORIES(test_atcs_driver PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../../drivers/telescope"
    "${CMAKE_BINARY_DIR}/drivers/telescope"
)
IF(NOT CMAKE_SYSTEM_NAME MATCHES "OpenBSD|FreeBSD|Darwin")
    TARGET_COMPILE_DEFINITIONS(test_atcs_driver PRIVATE -D_XOPEN_SOURCE=600 -D_POSIX_C_SOURCE=200809L)
ENDIF()
TARGET_LINK_LIBRARIES(test_atcs_driver
    indidriver
    ${GTEST_BOTH_LIBRARIES}
    ${CMAKE_THREAD_LIBS_INIT}
)
# openpty() is in libutil on FreeBSD and on glibc before 2.34. On macOS it is in libSystem.
IF(NOT APPLE)
    TARGET_LINK_LIBRARIES(test_atcs_driver util)
ENDIF()
ADD_TEST(test_atcs_driver test_atcs_driver)
