# SPDX-License-Identifier: Apache-2.0
# The airoxr-edge Debian package for an AIROX-R Edge computer (Ubuntu 26.04,
# arm64): the base controller, the navigator, the teleop, update and log tools,
# the Zenoh router, their systemd units and settings (including the named places). Built by the edge-arm64 preset:
#   cmake --preset edge-arm64 && cmake --build --preset edge-arm64 --target package
# Paths are relative to the package root (CPACK_PACKAGING_INSTALL_PREFIX "/").

set(AIROXR_ZENOHD_AARCH64 "$ENV{HOME}/.cache/airoxr-zenohd-aarch64/zenohd" CACHE FILEPATH
    "zenohd 1.10.2 for aarch64 Linux (scripts/get-zenohd.sh --aarch64)")
if(NOT EXISTS "${AIROXR_ZENOHD_AARCH64}")
    message(FATAL_ERROR "No zenohd for aarch64 at ${AIROXR_ZENOHD_AARCH64}: run scripts/get-zenohd.sh --aarch64")
endif()

install(TARGETS base_controller navigator RUNTIME DESTINATION usr/lib/airoxr)
install(PROGRAMS "$<TARGET_FILE:teleop_cli>" DESTINATION usr/bin RENAME airoxr-teleop)
install(PROGRAMS "$<TARGET_FILE:update_cli>" DESTINATION usr/bin RENAME airoxr-update)
install(PROGRAMS "$<TARGET_FILE:airoxr_log>" DESTINATION usr/bin RENAME airoxr-log)
install(PROGRAMS "${AIROXR_ZENOHD_AARCH64}" DESTINATION usr/lib/airoxr)
install(FILES systemd/airoxr-zenohd.service systemd/airoxr-base-controller.service
              systemd/airoxr-navigator.service
        DESTINATION usr/lib/systemd/system)
install(FILES sysusers-airoxr.conf DESTINATION usr/lib/sysusers.d RENAME airoxr.conf)
install(FILES etc/edge.env etc/zenohd.json5 etc/places.toml DESTINATION etc/airoxr)
install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" "${PROJECT_SOURCE_DIR}/NOTICE"
        DESTINATION usr/share/doc/airoxr-edge)

set(CPACK_GENERATOR DEB)
set(CPACK_PACKAGE_NAME airoxr-edge)
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGING_INSTALL_PREFIX "/")
set(CPACK_STRIP_FILES TRUE)
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE arm64)
set(CPACK_DEBIAN_PACKAGE_SECTION misc)
set(CPACK_DEBIAN_PACKAGE_PRIORITY optional)
set(CPACK_PACKAGE_CONTACT "AIROX-R <146466851+Absurd28@users.noreply.github.com>")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "AIROX-R Edge: base controller, navigator, Zenoh router and tools")
set(CPACK_PACKAGE_DESCRIPTION
    "AIROX-R's services for a robot computer: the base controller (commands through
the permission broker, arming by signed token, deadman and task watchdog), the
navigator (goals by name or position, decided and logged by the broker), their
hash-chained action logs on disk, the Zenoh router that Core's nodes and ROS 2
(rmw_zenoh) share, and the teleop, firmware update and log tools. Not certified for any safety use.")
# Set by hand: dpkg-shlibdeps cannot read arm64 libraries on an amd64 host.
set(CPACK_DEBIAN_PACKAGE_DEPENDS "libc6 (>= 2.36), libstdc++6 (>= 14), libgcc-s1, systemd")
set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
    "${CMAKE_CURRENT_SOURCE_DIR}/debian/postinst"
    "${CMAKE_CURRENT_SOURCE_DIR}/debian/prerm"
    "${CMAKE_CURRENT_SOURCE_DIR}/debian/postrm"
    "${CMAKE_CURRENT_SOURCE_DIR}/debian/conffiles")
set(CPACK_DEBIAN_PACKAGE_CONTROL_STRICT_PERMISSION TRUE)
include(CPack)
