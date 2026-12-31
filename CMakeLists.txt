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
pkg_check_modules(LIBARCHIVE REQUIRED IMPORTED_TARGET libarchive>=3.3)
option(TARBOEDIT_ENABLE_SPELL_CHECK "Enable optional Hunspell dictionaries" ON)
if(TARBOEDIT_ENABLE_SPELL_CHECK)
    pkg_check_modules(HUNSPELL QUIET IMPORTED_TARGET hunspell>=1.6)
    if(NOT HUNSPELL_FOUND)
        message(STATUS "Hunspell not found; building without spelling engine (dictionary menu remains available)")
    endif()
endif()

find_program(GLIB_COMPILE_RESOURCES glib-compile-resources)
if(NOT GLIB_COMPILE_RESOURCES)
    message(FATAL_ERROR "glib-compile-resources is required to embed the About resources.")
endif()
set(additional_licensing_files
    assets/licenses/English-UK.txt
    assets/licenses/English-US.txt
    assets/licenses/GPL-2.txt
    assets/licenses/GPL-3.txt
    assets/licenses/GTK.txt
    assets/licenses/GtkSourceView.txt
    assets/licenses/Hunspell.txt
    assets/licenses/libarchive.txt)
# Platform-independent bundled packs: the original ZIPs travel inside the
# executable in every build, DEB, AppImage and Windows installer.
set(bundled_dictionary_files
    dictionaries/hunspell-en_GB-ise-2026.02.25.zip
    dictionaries/hunspell-en_US-2026.02.25.zip)
foreach(pack IN LISTS bundled_dictionary_files)
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${pack}")
        message(FATAL_ERROR "Missing bundled dictionary: ${pack}")
    endif()
endforeach()
set(resources "${CMAKE_CURRENT_BINARY_DIR}/tarboedit-resources.c")
add_custom_command(OUTPUT "${resources}"
    COMMAND "${GLIB_COMPILE_RESOURCES}" --generate-source --sourcedir "${CMAKE_CURRENT_SOURCE_DIR}"
        --target "${resources}" "${CMAKE_CURRENT_SOURCE_DIR}/assets/resources.xml"
    DEPENDS assets/resources.xml assets/festive.ini assets/cat.png assets/mode7-smooth.ttf License.txt packaging/tarboedit.svg
        assets/Mode7.txt ${additional_licensing_files} ${bundled_dictionary_files}
        assets/language-specs/cupl.lang
        assets/language-specs/asm65-common.lang assets/language-specs/ca65.lang assets/language-specs/beebasm.lang assets/language-specs/asm6502caed.lang
        assets/language-specs/m68k.lang
        assets/language-specs/z80.lang
        assets/language-specs/asm65c02caed.lang assets/language-specs/asm65816caed.lang
        assets/language-specs/turbo-pascal.lang
        assets/styles/dark-grey.xml assets/styles/black-white.xml
        assets/styles/green-mono.xml assets/styles/amber-mono.xml
    VERBATIM)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties("${resources}" PROPERTIES COMPILE_OPTIONS -Wno-overlength-strings)
endif()
add_executable(tarboedit
    src/editor.c
    src/tabs.c src/tab-layout.c src/file-drop.c
    src/session.c src/session-storage.c src/file-io.c src/textfile.c src/bounded-file.c
    src/appearance.c src/preferences.c src/dialog-chrome.c src/about.c src/easter-egg.c src/festive.c src/festive-schedule.c src/festive-art.c
    src/spell-check.c src/spell-dictionary.c src/editor-toast.c
    src/dictionary-manager.c src/dictionary-archive.c src/dictionary-changes.c src/dictionary-lock.c
    src/folding.c src/folding-limits.c src/hover-menu.c src/line-ops.c src/bulk-edit.c src/bulk-edit-buffer.c src/search.c src/search-engine.c src/search-worker.c
    src/language-picker.c src/profile.c src/profile-safety.c src/udl-import.c src/shell-commands.c src/command-process.c
    "${resources}")
if(WIN32)
    enable_language(RC)
    set(icon_resource "${CMAKE_CURRENT_BINARY_DIR}/tarboedit.rc")
    configure_file(packaging/tarboedit.rc.in "${icon_resource}" @ONLY)
    set_source_files_properties("${icon_resource}" PROPERTIES
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/tarboedit.ico")
    target_sources(tarboedit PRIVATE "${icon_resource}")
endif()
set_target_properties(tarboedit PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
target_link_libraries(tarboedit PRIVATE PkgConfig::GTK_SOURCE PkgConfig::LIBARCHIVE)
if(TARBOEDIT_ENABLE_SPELL_CHECK AND HUNSPELL_FOUND)
    target_link_libraries(tarboedit PRIVATE PkgConfig::HUNSPELL)
    target_compile_definitions(tarboedit PRIVATE TARBOEDIT_HAVE_HUNSPELL)
endif()
if(WIN32)
    target_link_libraries(tarboedit PRIVATE gdi32)
else()
    pkg_check_modules(FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig pangoft2)
    target_link_libraries(tarboedit PRIVATE PkgConfig::FONTCONFIG m)
endif()
target_compile_definitions(tarboedit PRIVATE TARBOEDIT_VERSION="${tarboedit_version}")
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(tarboedit PRIVATE "$<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-Wpedantic>"
        $<$<AND:$<COMPILE_LANGUAGE:C>,$<CONFIG:Release>>:-O2>)
endif()

# Enable executable hardening on the supported Linux and UCRT64 toolchains.
# Developer builds can opt out, but the installer scripts verify release binaries.
option(TARBOEDIT_HARDENING "Enable executable security hardening" ON)
if(TARBOEDIT_HARDENING AND (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    if(NOT CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        message(FATAL_ERROR "TarboEdit hardening requires GCC or Clang on this platform.")
    endif()
    include(CheckCCompilerFlag)
    check_c_compiler_flag(-fstack-protector-strong TARBOEDIT_STACK_PROTECTOR)
    if(NOT TARBOEDIT_STACK_PROTECTOR)
        message(FATAL_ERROR "The compiler does not support strong stack protection.")
    endif()
    target_compile_options(tarboedit PRIVATE $<$<COMPILE_LANGUAGE:C>:-fstack-protector-strong>)
    # The MinGW driver also needs the flag at link time to select its runtime.
    target_link_options(tarboedit PRIVATE -fstack-protector-strong)
    if(WIN32)
        target_link_options(tarboedit PRIVATE -Wl,--dynamicbase,--nxcompat)
        if(CMAKE_SIZEOF_VOID_P EQUAL 8)
            target_link_options(tarboedit PRIVATE -Wl,--high-entropy-va)
        endif()
    else()
        include(CheckPIESupported)
        check_pie_supported(LANGUAGES C OUTPUT_VARIABLE tarboedit_pie_error)
        if(NOT CMAKE_C_LINK_PIE_SUPPORTED)
            message(FATAL_ERROR "The linker does not support PIE: ${tarboedit_pie_error}")
        endif()
        set_property(TARGET tarboedit PROPERTY POSITION_INDEPENDENT_CODE TRUE)
        target_link_options(tarboedit PRIVATE -Wl,-z,relro,-z,now,-z,noexecstack)
        # Fortify needs optimisation; level 2 works with older supported glibc.
        # Respect stronger levels supplied by the build environment.
        include(CheckCSourceCompiles)
        check_c_source_compiles("#if !defined(_FORTIFY_SOURCE) || _FORTIFY_SOURCE < 2
#error No fortification
#endif
int main(void) { return 0; }" TARBOEDIT_EXTERNAL_FORTIFY)
        if(NOT TARBOEDIT_EXTERNAL_FORTIFY)
            target_compile_options(tarboedit PRIVATE
                "$<$<AND:$<COMPILE_LANGUAGE:C>,$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,$<CONFIG:MinSizeRel>>>:-U_FORTIFY_SOURCE;-D_FORTIFY_SOURCE=2>")
        endif()
    endif()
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
install(FILES ${additional_licensing_files} DESTINATION "${CMAKE_INSTALL_DOCDIR}/licenses")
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
    # Resolve libarchive and optional Hunspell ABI dependencies for this distribution.
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    include(CPack)
endif()

# Headless regression tests; opt in on development builds.
option(TARBOEDIT_BUILD_TESTS "Build TarboEdit regression tests" OFF)
if(TARBOEDIT_BUILD_TESTS)
    enable_testing()
    add_executable(tarboedit-test-dictionary-manager tests/test-dictionary-manager.c src/dictionary-archive.c src/dictionary-changes.c src/dictionary-lock.c src/spell-dictionary.c src/bounded-file.c)
    target_link_libraries(tarboedit-test-dictionary-manager PRIVATE PkgConfig::LIBARCHIVE)
    add_executable(tarboedit-test-spell-dictionary tests/test-spell-dictionary.c src/spell-dictionary.c src/dictionary-lock.c src/bounded-file.c)
    add_executable(tarboedit-test-cupl-language tests/test-cupl-language.c)
    add_executable(tarboedit-test-asm65-language tests/test-asm65-language.c)
    add_executable(tarboedit-test-m68k-language tests/test-m68k-language.c)
    add_executable(tarboedit-test-z80-language tests/test-z80-language.c)
    add_executable(tarboedit-test-turbo-pascal-language tests/test-turbo-pascal-language.c)
    if(TARBOEDIT_ENABLE_SPELL_CHECK AND HUNSPELL_FOUND)
        target_link_libraries(tarboedit-test-dictionary-manager PRIVATE PkgConfig::HUNSPELL)
        target_compile_definitions(tarboedit-test-dictionary-manager PRIVATE TARBOEDIT_HAVE_HUNSPELL)
        target_link_libraries(tarboedit-test-spell-dictionary PRIVATE PkgConfig::HUNSPELL)
        target_compile_definitions(tarboedit-test-spell-dictionary PRIVATE TARBOEDIT_HAVE_HUNSPELL)
    endif()
    add_executable(tarboedit-test-command-process tests/test-command-process.c src/command-process.c)
    add_executable(tarboedit-test-bounded-file tests/test-bounded-file.c src/bounded-file.c)
    add_executable(tarboedit-test-bulk-edit tests/test-bulk-edit.c src/bulk-edit.c)
    add_executable(tarboedit-test-line-ops tests/test-line-ops.c src/line-ops.c src/bulk-edit.c src/bulk-edit-buffer.c)
    add_executable(tarboedit-test-folding-limits tests/test-folding-limits.c src/folding-limits.c)
    add_executable(tarboedit-test-tab-layout tests/test-tab-layout.c src/tab-layout.c)
    add_executable(tarboedit-test-session-storage tests/test-session-storage.c src/session-storage.c src/bounded-file.c)
    add_executable(tarboedit-test-textfile tests/test-textfile.c src/textfile.c src/bounded-file.c)
    add_executable(tarboedit-test-profile-safety tests/test-profile-safety.c src/profile-safety.c)
    add_executable(tarboedit-test-search tests/test-search.c src/search-engine.c src/search-worker.c)
    add_executable(tarboedit-test-preferences tests/test-preferences.c src/preferences.c src/bounded-file.c)
    add_executable(tarboedit-test-appearance tests/test-appearance.c src/appearance.c src/preferences.c src/dialog-chrome.c src/bounded-file.c src/festive.c src/festive-schedule.c src/festive-art.c)
    add_executable(tarboedit-test-festive tests/test-festive.c src/festive-schedule.c src/festive-art.c)
    target_compile_definitions(tarboedit-test-appearance PRIVATE TARBOEDIT_VERSION="${tarboedit_version}")
    if(WIN32)
        target_link_libraries(tarboedit-test-appearance PRIVATE gdi32)
    else()
        target_link_libraries(tarboedit-test-appearance PRIVATE PkgConfig::FONTCONFIG m)
        target_link_libraries(tarboedit-test-festive PRIVATE m)
    endif()
    foreach(test_target
            tarboedit-test-spell-dictionary tarboedit-test-dictionary-manager tarboedit-test-cupl-language tarboedit-test-asm65-language tarboedit-test-m68k-language tarboedit-test-z80-language tarboedit-test-turbo-pascal-language
            tarboedit-test-command-process tarboedit-test-bounded-file tarboedit-test-tab-layout tarboedit-test-session-storage
            tarboedit-test-textfile tarboedit-test-search tarboedit-test-profile-safety tarboedit-test-folding-limits tarboedit-test-bulk-edit tarboedit-test-line-ops
            tarboedit-test-preferences tarboedit-test-appearance tarboedit-test-festive)
        target_include_directories(${test_target} PRIVATE src)
        target_link_libraries(${test_target} PRIVATE PkgConfig::GTK_SOURCE)
        set_target_properties(${test_target} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED YES C_EXTENSIONS NO)
        if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(${test_target} PRIVATE -Wall -Wextra -Wpedantic)
        endif()
    endforeach()
    add_test(NAME dictionary-manager COMMAND tarboedit-test-dictionary-manager)
    set_tests_properties(dictionary-manager PROPERTIES TIMEOUT 30
        ENVIRONMENT "TARBOEDIT_TEST_DICTIONARY_DIR=${CMAKE_CURRENT_SOURCE_DIR}/dictionaries")
    add_test(NAME cupl-language COMMAND tarboedit-test-cupl-language)
    set_tests_properties(cupl-language PROPERTIES TIMEOUT 20
        ENVIRONMENT "TARBOEDIT_TEST_LANGUAGE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/assets/language-specs")
    add_test(NAME asm65-language COMMAND tarboedit-test-asm65-language)
    set_tests_properties(asm65-language PROPERTIES TIMEOUT 20
        ENVIRONMENT "TARBOEDIT_TEST_LANGUAGE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/assets/language-specs")
    add_test(NAME m68k-language COMMAND tarboedit-test-m68k-language)
    set_tests_properties(m68k-language PROPERTIES TIMEOUT 20
        ENVIRONMENT "TARBOEDIT_TEST_LANGUAGE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/assets/language-specs")
    add_test(NAME z80-language COMMAND tarboedit-test-z80-language)
    set_tests_properties(z80-language PROPERTIES TIMEOUT 20
        ENVIRONMENT "TARBOEDIT_TEST_LANGUAGE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/assets/language-specs")
    add_test(NAME turbo-pascal-language COMMAND tarboedit-test-turbo-pascal-language)
    set_tests_properties(turbo-pascal-language PROPERTIES TIMEOUT 20
        ENVIRONMENT "TARBOEDIT_TEST_LANGUAGE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/assets/language-specs")
    add_test(NAME spell-dictionary COMMAND tarboedit-test-spell-dictionary)
    set_tests_properties(spell-dictionary PROPERTIES TIMEOUT 20)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        add_test(NAME release-metadata COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/test-release-metadata.sh" "${CMAKE_C_COMPILER}")
        set_tests_properties(release-metadata PROPERTIES TIMEOUT 30)
    endif()
    add_test(NAME command-process COMMAND tarboedit-test-command-process)
    add_test(NAME bounded-file COMMAND tarboedit-test-bounded-file)
    add_test(NAME bulk-edit COMMAND tarboedit-test-bulk-edit)
    add_test(NAME line-ops COMMAND tarboedit-test-line-ops)
    set_tests_properties(line-ops PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
    add_test(NAME folding-limits COMMAND tarboedit-test-folding-limits)
    add_test(NAME tab-layout COMMAND tarboedit-test-tab-layout)
    add_test(NAME session-storage COMMAND tarboedit-test-session-storage)
    add_test(NAME textfile COMMAND tarboedit-test-textfile)
    add_test(NAME search COMMAND tarboedit-test-search)
    add_test(NAME profile-safety COMMAND tarboedit-test-profile-safety)
    add_test(NAME preferences COMMAND tarboedit-test-preferences)
    add_test(NAME appearance COMMAND tarboedit-test-appearance)
    add_test(NAME festive COMMAND tarboedit-test-festive)
    set_tests_properties(festive PROPERTIES TIMEOUT 20
        ENVIRONMENT "TARBOEDIT_TEST_FESTIVE_INI=${CMAKE_CURRENT_SOURCE_DIR}/assets/festive.ini")
    set_tests_properties(command-process bounded-file preferences search profile-safety PROPERTIES TIMEOUT 20)
endif()
