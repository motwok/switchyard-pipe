# SPDX-License-Identifier: AGPL-3.0-or-later
# Installation and CPack for .deb/.rpm (PKG-2). Windows: packaging/windows, macOS: packaging/macos.
if(WIN32 OR APPLE)
  return()
endif()

# Package versions may not contain "-" (RPM); 1.2.3-dev becomes 1.2.3~dev.
string(REPLACE "-" "~" SWITCHYARD_PIPE_PACKAGE_VERSION "${SWITCHYARD_PIPE_VERSION}")
if(NOT SWITCHYARD_PIPE_PACKAGE_VERSION MATCHES "^[0-9]")
  set(SWITCHYARD_PIPE_PACKAGE_VERSION "0.0.0~${SWITCHYARD_PIPE_PACKAGE_VERSION}")
endif()

set(linux "${PROJECT_SOURCE_DIR}/packaging/linux")
install(TARGETS switchyard-pipe RUNTIME DESTINATION bin)
install(FILES "${linux}/switchyard-pipe@.service" DESTINATION lib/systemd/system)
install(FILES "${linux}/tmpfiles.conf" DESTINATION lib/tmpfiles.d RENAME switchyard-pipe.conf)
install(FILES "${PROJECT_SOURCE_DIR}/packaging/example.conf" "${PROJECT_SOURCE_DIR}/LICENSE"
              "${PROJECT_SOURCE_DIR}/NOTICE" DESTINATION share/doc/switchyard-pipe)

set(scripts "${CMAKE_BINARY_DIR}/packaging")
foreach(script IN ITEMS postinst prerm postrm)
  file(COPY "${linux}/${script}" DESTINATION "${scripts}" FILE_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE
       GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
endforeach()

set(CPACK_PACKAGE_NAME switchyard-pipe)
set(CPACK_PACKAGE_VERSION "${SWITCHYARD_PIPE_PACKAGE_VERSION}")
set(CPACK_PACKAGE_VENDOR "Emmo Emminghaus")
set(CPACK_PACKAGE_CONTACT "Emmo Emminghaus")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/motwok/switchyard-pipe")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Connects local pipes and Unix sockets over TLS between hosts")
set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
# Own resource files: cpack may run on the host of the build container, without its CMake templates.
set(CPACK_PACKAGE_DESCRIPTION_FILE "${PROJECT_SOURCE_DIR}/README.md")
set(CPACK_RESOURCE_FILE_LICENSE "${PROJECT_SOURCE_DIR}/LICENSE")
set(CPACK_RESOURCE_FILE_README "${PROJECT_SOURCE_DIR}/README.md")
set(CPACK_RESOURCE_FILE_WELCOME "${PROJECT_SOURCE_DIR}/README.md")
set(CPACK_GENERATOR DEB RPM)
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_SECTION net)
set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA "${scripts}/postinst;${scripts}/prerm;${scripts}/postrm")
set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
set(CPACK_RPM_PACKAGE_LICENSE "AGPL-3.0-or-later")
set(CPACK_RPM_PACKAGE_URL "${CPACK_PACKAGE_HOMEPAGE_URL}")
set(CPACK_RPM_POST_INSTALL_SCRIPT_FILE "${scripts}/postinst")
set(CPACK_RPM_PRE_UNINSTALL_SCRIPT_FILE "${scripts}/prerm")
set(CPACK_RPM_POST_UNINSTALL_SCRIPT_FILE "${scripts}/postrm")
set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION /usr/lib/systemd /usr/lib/systemd/system /usr/lib/tmpfiles.d
    /usr/share/doc)
include(CPack)
