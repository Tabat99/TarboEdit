# Build TarboEdit, compile its embedded resources, and define install and Debian package rules.

cmake_minimum_required(VERSION 3.16)
set(version_file "${CMAKE_CURRENT_SOURCE_DIR}/Version.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${version_file}")
file(READ "${version_file}" tarboedit_version)
string(STRIP "${tarboedit_version}" tarboedit_version)
if(NOT tarboedit_version MATCHES "^[0-9][0-9A-Za-z]*(\\.[0-9A-Za-z]+)*$")
    message(FATAL_ERROR "Version.txt must start with a digit and use letters, digits and dots, for example 2.4D.")
endif()

# CMake's project(VERSION) only accepts numeric components.
project(TarboEdit LANGUAGES C)

include(GNUInstallDirs)
find_package(PkgConfig REQUIRED)
pkg_check_modules(GTK_SOURCE REQUIRED IMPORTED_TARGET gtksourceview-4>=4.0)

find_program(GLIB_COMPILE_RESOURCES glib-compile-resources)
if(NOT GLIB_COMPILE_RESOURCES)
    message(FATAL_ERROR "glib-compile-resources is required to embed the About resources.")
endif()
set(resources "${CMAKE_CURRENT_BINARY_DIR}/tarboedit-resources.c")
add_custom_command(OUTPUT "${resources}"
    COMMAND "${GLIB_COMPILE_RESOURCES}" --generate-source --sourcedir "${CMAKE_CURRENT_SOURCE_DIR}"
        --target "${resources}" "${CMAKE_CURRENT_SOURCE_DIR}/assets/resources.xml"
    DEPENDS assets/resources.xml assets/cat.png assets/mode7-smooth.ttf License.txt packaging/tarboedit.svg
        assets/styles/dark-grey.xml assets/styles/black-white.xml
        assets/styles/green-mono.xml assets/styles/amber-mono.xml
    VERBATIM)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties("${resources}" PROPERTIES COMPILE_OPTIONS -Wno-overlength-strings)
endif()
add_executable(tarboedit src/editor.c src/dialog-chrome.c src/folding.c src/hover-menu.c src/line-ops.c src/about.c src/search.c src/language-picker.c src/profile.c src/udl-import.c src/shell-commands.c src/textfile.c "${resources}")
if(WIN32)
    enable_language(RC)
    set(icon_resource "${CMAKE_CURRENT_BINARY_DIR}/tarboedit.rc")
    configure_file(packaging/tarboedit.rc.in "${icon_resource}" @ONLY)
    set_source_files_properties("${icon_resource}" PROPERTIES
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/tarboedit.ico")
    target_sources(tarboedit PRIVATE "${icon_resource}")
endif()
set_target_properties(tarboedit PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
target_link_libraries(tarboedit PRIVATE PkgConfig::GTK_SOURCE)
if(WIN32)
    target_link_libraries(tarboedit PRIVATE gdi32)
else()
    pkg_check_modules(FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig pangoft2)
    target_link_libraries(tarboedit PRIVATE PkgConfig::FONTCONFIG)
endif()
target_compile_definitions(tarboedit PRIVATE TARBOEDIT_VERSION="${tarboedit_version}")
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(tarboedit PRIVATE -Wall -Wextra -Wpedantic
        $<$<CONFIG:Release>:-O2>)
endif()

# Optimise across C files when the release toolchain supports it.
include(CheckIPOSupported)
check_ipo_supported(RESULT tarboedit_ipo LANGUAGES C)
if(tarboedit_ipo)
    set_property(TARGET tarboedit PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()

install(TARGETS tarboedit RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
if(NOT WIN32)
    install(FILES org.tarboedit.TarboEdit.desktop DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
    install(FILES packaging/tarboedit.svg DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps")
    install(FILES packaging/org.tarboedit.TarboEdit.metainfo.xml DESTINATION "${CMAKE_INSTALL_DATADIR}/metainfo")
endif()
install(FILES License.txt assets/Mode7.txt DESTINATION "${CMAKE_INSTALL_DOCDIR}")
install(DIRECTORY examples/ DESTINATION "${CMAKE_INSTALL_DOCDIR}/examples"
    PATTERN "demo.recipe" EXCLUDE PATTERN "recipe.lang" EXCLUDE PATTERN "recipe-dark.xml" EXCLUDE)

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/package-version.txt" "${tarboedit_version}\n")

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_sources(tarboedit PRIVATE src/file-defaults.c)
    pkg_check_modules(GIO_UNIX REQUIRED IMPORTED_TARGET gio-unix-2.0)
    target_link_libraries(tarboedit PRIVATE PkgConfig::GIO_UNIX)
    target_compile_definitions(tarboedit PRIVATE TARBOEDIT_LINUX_DEFAULTS)
    set(CPACK_GENERATOR "DEB")
    set(CPACK_STRIP_FILES TRUE)
    set(CPACK_PACKAGE_NAME "tarboedit")
    set(CPACK_PACKAGE_VERSION "${tarboedit_version}")
    set(CPACK_DEBIAN_PACKAGE_VERSION "${tarboedit_version}")
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Lightweight text and source editor")
    set(CPACK_PACKAGE_CONTACT "TarboEdit Project")
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
    set(CPACK_DEBIAN_PACKAGE_SECTION "editors")
    set(CPACK_DEBIAN_FILE_NAME "DEB-DEFAULT")
    set(CPACK_DEBIAN_PACKAGE_DEPENDS
        "libc6 (>= 2.34), libgtk-3-0t64 (>= 3.24) | libgtk-3-0 (>= 3.24), libgtksourceview-4-0 (>= 4.0), libfontconfig1, libpangoft2-1.0-0")
    include(CPack)
endif()
