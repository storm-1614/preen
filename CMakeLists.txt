cmake_minimum_required(VERSION 3.20)
project(preen VERSION 0.7.0 LANGUAGES CXX)
include(GNUInstallDirs)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON CACHE BOOL "Generate the compilation database")

# Record the short Git revision for the About page. A dirty tree is marked so
# a locally built binary never claims to be an exact release commit.
set(PREEN_GIT_REVISION "")
find_package(Git QUIET)
if(Git_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --short=7 HEAD
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        RESULT_VARIABLE PREEN_GIT_RESULT
        OUTPUT_VARIABLE PREEN_GIT_REVISION
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(NOT PREEN_GIT_RESULT EQUAL 0)
        set(PREEN_GIT_REVISION "")
    else()
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" diff-index --quiet HEAD --
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            RESULT_VARIABLE PREEN_GIT_DIRTY
            ERROR_QUIET)
        if(PREEN_GIT_DIRTY EQUAL 1)
            string(APPEND PREEN_GIT_REVISION "-dirty")
        endif()
    endif()
endif()

find_package(tomlplusplus CONFIG REQUIRED)
find_package(SQLite3 REQUIRED)

add_library(preen_core
    src/core/scan.cpp
    src/core/large_files.cpp
    src/core/cache_cleanup.cpp
    src/core/app_cleanup.cpp
    src/core/pacman_cleanup.cpp
    src/core/apt.cpp
    src/core/package_manager.cpp
    src/core/installed_packages.cpp
    src/core/journal_cleanup.cpp
    src/core/log_cleanup.cpp
    src/core/clipse_images.cpp
    src/core/system_cache.cpp
    src/core/process.cpp
    src/core/byte_size.cpp
    src/core/disk_sources.cpp
    src/core/cleanup_rules.cpp
    src/core/i18n.cpp
    src/core/about.cpp
    src/core/trash.cpp
    src/core/settings.cpp
    src/core/file_preview.cpp)
target_include_directories(preen_core PUBLIC include)
target_compile_features(preen_core PUBLIC cxx_std_20)
target_link_libraries(preen_core PRIVATE tomlplusplus::tomlplusplus SQLite::SQLite3)
# Runtime data is loaded from rules/ and i18n/. A build tree keeps using the
# checked-out copies so the TUI can be run without installing; packaged builds
# set PREEN_DATA_DIR to the final location (normally /usr/share/preen).
set(PREEN_DATA_DIR "${CMAKE_INSTALL_FULL_DATADIR}/preen" CACHE PATH
    "Installed runtime data directory containing rules/ and i18n/")
target_compile_definitions(preen_core PRIVATE
    PREEN_RULES_DIR="${PREEN_DATA_DIR}/rules"
    PREEN_I18N_DIR="${PREEN_DATA_DIR}/i18n")
option(PREEN_DEV_DATA "Prefer the checked-out rules/ and i18n/ in build-tree runs" ON)
if(PREEN_DEV_DATA)
    target_compile_definitions(preen_core PRIVATE
        PREEN_SOURCE_RULES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/rules"
        PREEN_SOURCE_I18N_DIR="${CMAKE_CURRENT_SOURCE_DIR}/i18n")
endif()
target_compile_definitions(preen_core PUBLIC
    PREEN_VERSION="${PROJECT_VERSION}-alpha"
    PREEN_GIT_REVISION="${PREEN_GIT_REVISION}")
target_compile_options(preen_core PRIVATE -Wall -Wextra -Wpedantic)

# Thumbnails in the TUI detail pane are optional so an offline or minimal
# build still works; text previews never depend on an image library.
option(PREEN_PREVIEW "Decode PNG/JPEG thumbnails for the TUI detail pane" ON)
if(PREEN_PREVIEW)
    find_package(PNG QUIET)
    if(PNG_FOUND)
        target_link_libraries(preen_core PRIVATE PNG::PNG)
        target_compile_definitions(preen_core PUBLIC PREEN_HAVE_PNG=1)
    endif()
    find_package(JPEG QUIET)
    if(JPEG_FOUND)
        target_link_libraries(preen_core PRIVATE JPEG::JPEG)
        target_compile_definitions(preen_core PUBLIC PREEN_HAVE_JPEG=1)
    endif()
endif()

add_executable(preen-log-helper src/privilege/log_helper.cpp)
target_link_libraries(preen-log-helper PRIVATE preen_core)
target_compile_options(preen-log-helper PRIVATE -Wall -Wextra -Wpedantic)

add_executable(preen-system-cache-helper src/privilege/system_cache_helper.cpp)
target_link_libraries(preen-system-cache-helper PRIVATE preen_core)
target_compile_options(preen-system-cache-helper PRIVATE -Wall -Wextra -Wpedantic)
target_compile_definitions(preen_core PRIVATE
    PREEN_SYSTEM_CACHE_HELPER="${CMAKE_INSTALL_FULL_LIBDIR}/preen/preen-system-cache-helper")

add_executable(preen-scan src/cli/main.cpp)
target_link_libraries(preen-scan PRIVATE preen_core)
target_compile_options(preen-scan PRIVATE -Wall -Wextra -Wpedantic)

find_package(PkgConfig REQUIRED)
pkg_check_modules(NCURSESW REQUIRED IMPORTED_TARGET ncursesw)
find_package(Threads REQUIRED)
option(PREEN_FTXUI "Build the FTXUI frontend" ON)

add_executable(preen
    src/tui/tui.cpp
    src/tui/ncurses_tui.cpp
    src/tui/cache_cleanup_view.cpp
    src/tui/pacman_view.cpp
    src/tui/apt_cache_view.cpp
    src/tui/installed_software_view.cpp
    src/tui/journal_view.cpp
    src/tui/log_view.cpp
    src/tui/large_files_view.cpp
    src/tui/overview_view.cpp
    src/tui/trash_view.cpp
    src/tui/system_cache_view.cpp)
target_link_libraries(preen PRIVATE preen_core PkgConfig::NCURSESW Threads::Threads)
target_compile_options(preen PRIVATE -Wall -Wextra -Wpedantic)

if(PREEN_FTXUI)
    find_package(ftxui 6.1 CONFIG QUIET)
    if(NOT ftxui_FOUND)
        include(FetchContent)
        set(FTXUI_BUILD_DOCS OFF CACHE BOOL "" FORCE)
        set(FTXUI_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(FTXUI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(FTXUI_BUILD_TESTS_FUZZER OFF CACHE BOOL "" FORCE)
        set(FTXUI_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
        set(FTXUI_CLANG_TIDY OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(ftxui
            GIT_REPOSITORY https://github.com/ArthurSonzogni/FTXUI.git
            GIT_TAG v6.1.9
            GIT_SHALLOW TRUE
            GIT_PROGRESS TRUE)
        FetchContent_MakeAvailable(ftxui)
    endif()
    target_sources(preen PRIVATE src/tui/ftxui_tui.cpp)
    target_link_libraries(preen PRIVATE ftxui::screen ftxui::dom ftxui::component)
    target_compile_definitions(preen PRIVATE PREEN_HAVE_FTXUI=1)
endif()

install(TARGETS preen preen-scan RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(TARGETS preen-system-cache-helper preen-log-helper
        RUNTIME DESTINATION ${CMAKE_INSTALL_LIBDIR}/preen)
install(DIRECTORY rules/ DESTINATION ${CMAKE_INSTALL_DATADIR}/preen/rules)
install(DIRECTORY i18n/ DESTINATION ${CMAKE_INSTALL_DATADIR}/preen/i18n)
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/preen)

include(CTest)
if(BUILD_TESTING)
    add_executable(byte_size_test tests/byte_size_test.cpp)
    target_link_libraries(byte_size_test PRIVATE preen_core)
    add_test(NAME byte_size_format COMMAND byte_size_test)
    add_executable(settings_test tests/settings_test.cpp)
    target_link_libraries(settings_test PRIVATE preen_core)
    add_test(NAME user_settings COMMAND settings_test)
    add_executable(version_test tests/version_test.cpp)
    target_link_libraries(version_test PRIVATE preen_core)
    add_test(NAME version_metadata COMMAND version_test)
    add_executable(about_test tests/about_test.cpp)
    target_link_libraries(about_test PRIVATE preen_core)
    add_test(NAME about_page COMMAND about_test)
    add_executable(disk_sources_test tests/disk_sources_test.cpp)
    target_link_libraries(disk_sources_test PRIVATE preen_core)
    add_test(NAME disk_sources COMMAND disk_sources_test)
    add_executable(scan_test tests/scan_test.cpp)
    target_link_libraries(scan_test PRIVATE preen_core)
    foreach(test_name IN ITEMS tree hardlinks sparse symlinks permission searchable_parent progress cancellation missing)
        add_test(NAME scan_${test_name} COMMAND scan_test ${test_name})
        set_tests_properties(scan_${test_name} PROPERTIES ENVIRONMENT "TMPDIR=${CMAKE_CURRENT_BINARY_DIR}")
    endforeach()
    add_executable(large_files_test tests/large_files_test.cpp)
    target_link_libraries(large_files_test PRIVATE preen_core)
    foreach(test_name IN ITEMS ranking filters limit symlinks sparse cancellation trash trash_changed trash_safety index_roundtrip index_filter index_replace index_remove index_cache index_incremental index_missing missing)
        add_test(NAME large_files_${test_name} COMMAND large_files_test ${test_name})
        set_tests_properties(large_files_${test_name} PROPERTIES ENVIRONMENT "TMPDIR=${CMAKE_CURRENT_BINARY_DIR}")
    endforeach()
    add_executable(file_preview_test tests/file_preview_test.cpp)
    target_link_libraries(file_preview_test PRIVATE preen_core)
    add_test(NAME file_preview COMMAND file_preview_test)
    add_executable(thumbnail_test tests/thumbnail_test.cpp)
    target_link_libraries(thumbnail_test PRIVATE preen_core)
    add_test(NAME thumbnail_cleanup COMMAND thumbnail_test)
    add_executable(app_cleanup_test tests/app_cleanup_test.cpp)
    target_link_libraries(app_cleanup_test PRIVATE preen_core)
    add_test(NAME app_cleanup COMMAND app_cleanup_test)
    set_tests_properties(app_cleanup PROPERTIES ENVIRONMENT "TMPDIR=${CMAKE_CURRENT_BINARY_DIR};PREEN_MOUNTS_FILE=/dev/null")
    add_executable(cache_locations_test tests/cache_locations_test.cpp)
    target_link_libraries(cache_locations_test PRIVATE preen_core)
    add_test(NAME cache_locations COMMAND cache_locations_test)
    set_tests_properties(cache_locations PROPERTIES ENVIRONMENT "TMPDIR=${CMAKE_CURRENT_BINARY_DIR}")
    add_executable(system_cache_test tests/system_cache_test.cpp)
    target_link_libraries(system_cache_test PRIVATE preen_core)
    add_test(NAME system_cache COMMAND system_cache_test)
    set_tests_properties(system_cache PROPERTIES ENVIRONMENT "TMPDIR=${CMAKE_CURRENT_BINARY_DIR}")
    add_executable(trash_test tests/trash_test.cpp)
    target_link_libraries(trash_test PRIVATE preen_core)
    add_test(NAME trash_cleanup COMMAND trash_test)
    set_tests_properties(trash_cleanup PROPERTIES ENVIRONMENT "TZ=UTC")
    add_executable(apt_test tests/apt_test.cpp)
    target_link_libraries(apt_test PRIVATE preen_core)
    add_test(NAME apt_backend COMMAND apt_test)

    add_executable(pacman_test tests/pacman_test.cpp)
    target_link_libraries(pacman_test PRIVATE preen_core)
    add_test(NAME pacman_cleanup COMMAND pacman_test)
    add_executable(installed_packages_test tests/installed_packages_test.cpp)
    target_link_libraries(installed_packages_test PRIVATE preen_core)
    add_test(NAME installed_packages COMMAND installed_packages_test)
    add_executable(journal_test tests/journal_test.cpp)
    target_link_libraries(journal_test PRIVATE preen_core)
    add_test(NAME journal_cleanup COMMAND journal_test)
    add_executable(log_cleanup_test tests/log_cleanup_test.cpp)
    target_link_libraries(log_cleanup_test PRIVATE preen_core)
    add_test(NAME log_cleanup COMMAND log_cleanup_test)
    set_tests_properties(log_cleanup PROPERTIES ENVIRONMENT "TZ=UTC")
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME tui_trash_age_cleanup COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/trash_smoke.py $<TARGET_FILE:preen>)
        add_test(NAME tui_trash_locations_ncurses COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/trash_locations_smoke.py $<TARGET_FILE:preen> ncurses)
        add_executable(pacman_view_test tests/pacman_view_test.cpp src/tui/pacman_view.cpp)
        target_include_directories(pacman_view_test PRIVATE src/tui)
        target_link_libraries(pacman_view_test PRIVATE preen_core PkgConfig::NCURSESW)
        add_test(NAME pacman_terminal_authorization COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/pacman_auth_smoke.py $<TARGET_FILE:pacman_view_test>)
        add_test(NAME pacman_terminal_authorization_english COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/pacman_auth_smoke.py $<TARGET_FILE:pacman_view_test> english)
        add_executable(installed_software_view_test tests/installed_software_view_test.cpp
            src/tui/installed_software_view.cpp)
        target_include_directories(installed_software_view_test PRIVATE src/tui)
        target_link_libraries(installed_software_view_test PRIVATE preen_core PkgConfig::NCURSESW)
        add_test(NAME installed_software_terminal_authorization COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/installed_software_auth_smoke.py
            $<TARGET_FILE:installed_software_view_test>)
        add_executable(journal_view_test tests/journal_view_test.cpp src/tui/journal_view.cpp)
        target_include_directories(journal_view_test PRIVATE src/tui)
        target_link_libraries(journal_view_test PRIVATE preen_core PkgConfig::NCURSESW)
        add_test(NAME journal_terminal_authorization COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/journal_auth_smoke.py $<TARGET_FILE:journal_view_test>)
        add_executable(log_view_test tests/log_view_test.cpp src/tui/log_view.cpp src/tui/journal_view.cpp)
        target_include_directories(log_view_test PRIVATE src/tui)
        target_link_libraries(log_view_test PRIVATE preen_core PkgConfig::NCURSESW)
        add_test(NAME log_terminal_authorization COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/log_auth_smoke.py $<TARGET_FILE:log_view_test>)
        add_test(NAME tui_navigation COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/tui_smoke.py $<TARGET_FILE:preen>)
        add_test(NAME tui_thumbnail_cleanup COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/tui_smoke.py $<TARGET_FILE:preen> cleanup)
        add_test(NAME tui_thumbnail_folder_selection COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/tui_smoke.py $<TARGET_FILE:preen> folder_cleanup)
        add_test(NAME tui_yay_direct_selection COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/tui_smoke.py $<TARGET_FILE:preen> yay_cleanup)
        add_test(NAME tui_default_english COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/tui_smoke.py $<TARGET_FILE:preen> english)
        add_test(NAME tui_language_fallback COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/tui_smoke.py $<TARGET_FILE:preen> language_fallback)
        add_test(NAME tui_about_ncurses COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/tui_smoke.py $<TARGET_FILE:preen> about)
        add_test(NAME tui_large_files_ncurses COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/large_files_smoke.py $<TARGET_FILE:preen> ncurses)
        add_test(NAME tui_app_cleanup_ncurses COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/app_cleanup_smoke.py $<TARGET_FILE:preen>)
        if(PREEN_FTXUI)
            add_test(NAME tui_large_files_ftxui COMMAND ${Python3_EXECUTABLE} -B
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/large_files_smoke.py $<TARGET_FILE:preen> ftxui)
            add_test(NAME tui_trash_locations_ftxui COMMAND ${Python3_EXECUTABLE} -B
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/trash_locations_smoke.py $<TARGET_FILE:preen> ftxui)
        endif()
        add_test(NAME tui_frontend_cli COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/tui_frontend_cli.py $<TARGET_FILE:preen>)
        if(PREEN_FTXUI)
            set(ftxui_modes colors default environment help help_zh about about_zh
                help_prompt theme theme_cli filter_browse filter_cache settings_theme
                settings_language settings_frontend navigation detail_pane detail_narrow
                detail_preview vim_motion cleanup yay_directory trash system_logs app_cleanup
                clipse_images)
            if(PNG_FOUND)
                list(APPEND ftxui_modes detail_thumbnail)
            endif()
            foreach(ftxui_mode IN LISTS ftxui_modes)
                add_test(NAME tui_ftxui_${ftxui_mode} COMMAND ${Python3_EXECUTABLE} -B
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/tui_ftxui_smoke.py $<TARGET_FILE:preen> ${ftxui_mode})
            endforeach()
        endif()
    endif()
endif()

option(PREEN_QT "Build the Qt 6 desktop frontend when available" ON)
if(PREEN_QT)
    find_package(Qt6 QUIET COMPONENTS Widgets Concurrent)
    if(Qt6_FOUND)
        add_library(preen_widgets STATIC src/qt/ui.cpp src/qt/preview.cpp src/qt/code_view.cpp
            src/qt/desktop.cpp src/qt/browser.cpp
            src/qt/cache.cpp src/qt/files.cpp src/qt/packages.cpp src/qt/system.cpp)
        target_link_libraries(preen_widgets PUBLIC preen_core Qt6::Widgets Qt6::Concurrent)
        target_compile_options(preen_widgets PRIVATE -Wall -Wextra -Wpedantic)
        add_executable(preen-qt src/qt/main.cpp)
        if(BUILD_TESTING)
            add_executable(qt_smoke tests/qt_smoke.cpp)
            set_target_properties(qt_smoke PROPERTIES AUTOMOC ON)
            target_link_libraries(qt_smoke PRIVATE preen_widgets)
            add_test(NAME qt_frontend COMMAND qt_smoke)
            set_tests_properties(qt_frontend PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
        endif()
        qt_add_resources(preen-qt "icons" PREFIX "/" BASE "src/qt" FILES src/qt/preen.svg)
        target_link_libraries(preen-qt PRIVATE preen_widgets)
        target_compile_options(preen-qt PRIVATE -Wall -Wextra -Wpedantic)
        install(TARGETS preen-qt RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
        install(FILES src/qt/preen.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
        install(FILES src/qt/preen.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
    else()
        message(STATUS "Qt 6 Widgets/Concurrent unavailable, skipping preen-qt")
    endif()
endif()
