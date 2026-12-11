cmake_minimum_required(VERSION 3.20)
project(Editroom LANGUAGES C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(ER_WINDOWS_RELEASE "Use the Windows release media encoders" OFF)
if(WIN32)
    option(ER_BUILD_GTK "Build the C/GTK reference application" OFF)
    option(ER_BUILD_QT "Build the Qt Quick desktop application" ON)
else()
    option(ER_BUILD_GTK "Build the C/GTK reference application" ON)
    option(ER_BUILD_QT "Build the Qt Quick desktop application" OFF)
endif()
option(ER_BUILD_4K60_DIAGNOSTIC "Build the optional Qt 4K60 media diagnostic" OFF)
set(ER_APP_VERSION "" CACHE STRING "Editroom release version without the leading v")
set(ER_UPDATE_REPOSITORY "Sakura520222/Editroom" CACHE STRING "GitHub owner/repository for update checks")
if(NOT ER_APP_VERSION STREQUAL "" AND
   NOT ER_APP_VERSION MATCHES "^[0-9]+[.][0-9]+[.][0-9]+([-+][0-9A-Za-z.+-]+)?$")
    message(FATAL_ERROR "ER_APP_VERSION must be a release version such as 1.2.5 or 1.2.5-beta.2")
endif()
if(NOT ER_UPDATE_REPOSITORY MATCHES "^[0-9A-Za-z-]+/[0-9A-Za-z_.-]+$")
    message(FATAL_ERROR "ER_UPDATE_REPOSITORY must name a GitHub owner/repository")
endif()
if(ER_WINDOWS_RELEASE AND NOT WIN32)
    message(FATAL_ERROR "ER_WINDOWS_RELEASE requires Windows")
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0 gio-2.0)
pkg_check_modules(JSON REQUIRED IMPORTED_TARGET json-glib-1.0)
if(ER_BUILD_GTK)
    pkg_check_modules(GTK REQUIRED IMPORTED_TARGET gtk4>=4.12 pango pangocairo)
endif()
pkg_check_modules(PANGO REQUIRED IMPORTED_TARGET pangocairo)
pkg_check_modules(MLT REQUIRED IMPORTED_TARGET mlt-framework-7)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
    libavformat libavcodec libavutil libavfilter libswresample libswscale)

add_library(editroom_core STATIC
    csrc/project.c csrc/clip_time.c csrc/track_edit.c csrc/ripple_edit.c
    csrc/clipboard.c csrc/relink.c csrc/media_library.c csrc/placement.c
    csrc/media.c csrc/fcpxml.c csrc/generated_text.c csrc/recovery_files.c csrc/windows_update.c
    csrc/mcp_server.c csrc/mcp_tools.c csrc/media_notes.c csrc/format_check.c csrc/transition.c csrc/clip_transform.c
    csrc/clip_grade.c csrc/render_grade.c csrc/clip_effects.c csrc/captions.c csrc/caption_render.c
    csrc/audio_retime.c csrc/hdr_preview.c csrc/transcription_audio.c csrc/scrub_proxy.c csrc/timeline_preview.c
    csrc/scrub_audio.c csrc/audio_waveform.c csrc/audio_duck.c csrc/audio_waveform_cache.c
    csrc/loudness.c csrc/export_audio.c csrc/source_frames.c csrc/analysis_audio.c
)
target_include_directories(editroom_core PUBLIC csrc)
target_link_libraries(editroom_core PUBLIC PkgConfig::GLIB PkgConfig::JSON PkgConfig::FFMPEG
                                    PRIVATE PkgConfig::MLT PkgConfig::PANGO)
target_compile_definitions(editroom_core PRIVATE
    ER_APP_VERSION="${ER_APP_VERSION}" ER_UPDATE_REPOSITORY="${ER_UPDATE_REPOSITORY}")
if(WIN32)
    target_link_libraries(editroom_core PRIVATE winhttp)
    enable_language(RC)
    set_source_files_properties(scripts/windows/editroom.rc PROPERTIES
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/scripts/windows/editroom.manifest")
    # MLT takes UTF-8 paths through narrow Windows APIs, including for its plugins.
    target_sources(editroom_core INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/scripts/windows/editroom.rc")
    pkg_get_variable(MLT_PREFIX mlt-framework-7 prefix)
    if(ER_WINDOWS_RELEASE)
        pkg_get_variable(FFMPEG_PREFIX libavformat prefix)
        if(NOT MLT_PREFIX STREQUAL FFMPEG_PREFIX)
            message(FATAL_ERROR "The release MLT and FFmpeg must be built in the same prefix")
        endif()
        target_compile_definitions(editroom_core PRIVATE ER_WINDOWS_RELEASE=1)
    else()
        target_compile_definitions(editroom_core PRIVATE "ER_MLT_DEVELOPMENT_PREFIX=\"${MLT_PREFIX}\"")
    endif()
else()
    target_link_libraries(editroom_core PUBLIC m)
endif()

if(ER_BUILD_GTK)
    add_executable(editroom csrc/editor.c csrc/timeline.c csrc/update_ui.c)
    target_link_libraries(editroom PRIVATE editroom_core PkgConfig::GTK)
    install(TARGETS editroom RUNTIME DESTINATION bin)
endif()

if(ER_BUILD_QT)
    enable_language(CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Qml Quick QuickControls2 Concurrent Network)
    find_package(Qt6 6.5 REQUIRED COMPONENTS LinguistTools)
    qt_standard_project_setup(REQUIRES 6.5)
    find_package(SDL2 2.0.4 CONFIG REQUIRED)
    add_library(editroom_face_detector STATIC
        Vendor/libfacedetection/src/facedetectcnn.cpp
        Vendor/libfacedetection/src/facedetectcnn-model.cpp
        Vendor/libfacedetection/src/facedetectcnn-data.cpp)
    set_target_properties(editroom_face_detector PROPERTIES AUTOMOC OFF AUTOUIC OFF)
    include(GenerateExportHeader)
    generate_export_header(editroom_face_detector
        BASE_NAME facedetection
        EXPORT_FILE_NAME "${CMAKE_CURRENT_BINARY_DIR}/face-detector/facedetection_export.h")
    target_include_directories(editroom_face_detector PUBLIC
        Vendor/libfacedetection/src "${CMAKE_CURRENT_BINARY_DIR}/face-detector")
    add_library(editroom_qt_controller STATIC
        qt/editor.cpp qt/editor.hpp qt/core.hpp qt/core_error.cpp qt/history.cpp qt/history.hpp qt/language.cpp qt/language.hpp qt/clip_properties.cpp qt/edit_commands.cpp qt/subtitles.cpp
        qt/preview.cpp qt/preview.hpp qt/mcp.cpp qt/mcp_images.cpp qt/mcp_speech.cpp qt/mcp_captions.cpp qt/mcp.hpp qt/workspace.cpp qt/workspace.hpp
        qt/export_queue.cpp qt/export_queue.hpp qt/updates.cpp qt/updates.hpp
        qt/editor_sessions.cpp qt/editor_sessions.hpp qt/transcription.cpp qt/transcription.hpp
        qt/transcript_cache.cpp qt/transcript_cache.hpp qt/speech_library.cpp qt/speech_library.hpp
        qt/scene_library.cpp qt/scene_library.hpp qt/scene_detector.cpp
        qt/platform_open.cpp qt/platform_open.hpp qt/scrub_cache.cpp qt/scrub_cache.hpp
        qt/media_edit.cpp qt/media_watch.cpp qt/media_watch.hpp qt/source_preview.cpp qt/source_preview.hpp
        qt/playback_preview.cpp qt/timeline_preview.cpp qt/timeline_preview.hpp qt/audio_scrub.cpp qt/audio_scrub.hpp
        qt/audio_analysis.cpp qt/audio_analysis.hpp qt/media_analyzer.cpp qt/media_analyzer.hpp
        qt/music_analysis.cpp qt/mcp_analysis.cpp qt/auto_edit.cpp qt/auto_edit.hpp qt/mcp_auto_edit.cpp)
    target_include_directories(editroom_qt_controller PUBLIC qt)
    target_compile_features(editroom_qt_controller PUBLIC cxx_std_20)
    set_target_properties(editroom_qt_controller PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_compile_definitions(editroom_qt_controller PUBLIC QT_NO_KEYWORDS)
    target_link_libraries(editroom_qt_controller PUBLIC editroom_core Qt6::Quick Qt6::Concurrent Qt6::Network
                                                  PRIVATE SDL2::SDL2 editroom_face_detector)
    if(WIN32)
        find_path(ER_CPPWINRT_INCLUDE_DIR winrt/Windows.AI.MachineLearning.h REQUIRED)
        target_include_directories(editroom_qt_controller SYSTEM PRIVATE "${ER_CPPWINRT_INCLUDE_DIR}")
        target_include_directories(editroom_qt_controller SYSTEM PRIVATE Vendor/tomlplusplus)
        target_sources(editroom_qt_controller PRIVATE qt/agent_connect.cpp qt/agent_connect.hpp
            qt/magic_controller.cpp qt/magic_controller.hpp qt/magic_references.cpp qt/magic_references.hpp)
        target_link_libraries(editroom_qt_controller PRIVATE runtimeobject ole32 oleaut32)
        set(scene_model "${CMAKE_CURRENT_SOURCE_DIR}/Vendor/yolox/yolox_nano.onnx")
        file(SHA256 "${scene_model}" scene_model_sha256)
        if(NOT scene_model_sha256 STREQUAL "c789161ed43c8269fcd4e67c67eeeb4e80c622da2eb296a20bc6007bd18a0b7d")
            message(FATAL_ERROR "The YOLOX Nano scene model checksum does not match the pinned release.")
        endif()
        configure_file("${scene_model}" "share/editroom/yolox_nano.onnx" COPYONLY)
        install(FILES "${scene_model}" DESTINATION share/editroom)
    endif()
    qt_add_executable(editroom_qt qt/main.cpp qt/command_line.cpp qt/command_line.hpp)
    target_link_libraries(editroom_qt PRIVATE editroom_qt_controller Qt6::QuickControls2)
    install(TARGETS editroom_qt RUNTIME DESTINATION bin BUNDLE DESTINATION .)
    if(WIN32)
        set_target_properties(editroom_qt PROPERTIES WIN32_EXECUTABLE TRUE)
        target_sources(editroom_qt PRIVATE scripts/windows/editroom-icon.rc)
        set_source_files_properties(docs/icon.png PROPERTIES QT_RESOURCE_ALIAS icon.png)
        qt_add_resources(editroom_qt editroom_brand PREFIX "/editroom-brand" FILES docs/icon.png)
        add_executable(editroom_cli qt/cli_main.cpp qt/command_line.cpp qt/command_line.hpp)
        target_link_libraries(editroom_cli PRIVATE editroom_core Qt6::Core)
        add_executable(editroom_portable WIN32 scripts/windows/portable-launcher.c scripts/windows/editroom-icon.rc)
        target_link_libraries(editroom_portable PRIVATE shell32)
        if(MINGW)
            target_link_options(editroom_portable PRIVATE -municode)
        endif()
        set_target_properties(editroom_portable PROPERTIES OUTPUT_NAME Editroom)
        install(TARGETS editroom_cli RUNTIME DESTINATION bin)
        install(TARGETS editroom_portable RUNTIME DESTINATION .)
        install(FILES scripts/windows/Editroom.ico DESTINATION .)
    endif()
    if(ER_BUILD_4K60_DIAGNOSTIC)
        add_executable(editroom_qt_4k60 tests/qt_4k60.cpp)
        target_link_libraries(editroom_qt_4k60 PRIVATE editroom_qt_controller)
    endif()
    set_target_properties(editroom_qt PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    if(APPLE)
        set_target_properties(editroom_qt PROPERTIES MACOSX_BUNDLE TRUE
            MACOSX_BUNDLE_BUNDLE_NAME Editroom MACOSX_BUNDLE_GUI_IDENTIFIER com.editroom.Editor
            MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/scripts/macos/Editroom-Info.plist.in")
    endif()
    set(editroom_qml qt/qml/Main.qml qt/qml/Timeline.qml qt/qml/TimelineClip.qml qt/qml/LevelMeter.qml
        qt/qml/ExportDialog.qml qt/qml/ExportQueueDialog.qml qt/qml/ClipProperties.qml qt/qml/UpdatesDialog.qml
        qt/qml/PropertyNumber.qml qt/qml/ColorFields.qml qt/qml/EffectsFields.qml qt/qml/CaptionsDialog.qml
        qt/qml/SequenceDialog.qml qt/qml/SettingsDialog.qml qt/qml/MagicDialog.qml)
    foreach(qml IN LISTS editroom_qml)
        get_filename_component(filename "${qml}" NAME)
        set_source_files_properties("${qml}" PROPERTIES QT_RESOURCE_ALIAS "${filename}")
    endforeach()
    qt_add_qml_module(editroom_qt
        URI Editroom
        VERSION 1.0
        OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/Editroom"
        QML_FILES ${editroom_qml}
    )
    file(GLOB editroom_translation_sources CONFIGURE_DEPENDS "qt/*.cpp" "qt/*.hpp")
    set(editroom_ts qt/i18n/editroom_zh_CN.ts qt/i18n/editroom_en_US.ts)
    set_source_files_properties(${editroom_ts} PROPERTIES
        OUTPUT_LOCATION "${CMAKE_CURRENT_BINARY_DIR}/translations")
    qt_add_translations(editroom_qt
        TS_FILES ${editroom_ts}
        QM_FILES_OUTPUT_VARIABLE editroom_qm
        SOURCES ${editroom_translation_sources} ${editroom_qml}
        LUPDATE_OPTIONS -no-obsolete
    )
    qt_add_resources(editroom_qt "editroom_translations"
        PREFIX "/i18n"
        BASE "${CMAKE_CURRENT_BINARY_DIR}/translations"
        FILES ${editroom_qm}
    )
    install(FILES ${editroom_qm} DESTINATION bin/translations)
endif()

include(CTest)
if(BUILD_TESTING)
    if(ER_WINDOWS_RELEASE)
        add_executable(editroom_mlt_preview_test tests/mlt_preview.c)
        target_link_libraries(editroom_mlt_preview_test PRIVATE editroom_core PkgConfig::MLT)
        add_test(NAME editroom_mlt_preview_test COMMAND editroom_mlt_preview_test)
        set_tests_properties(editroom_mlt_preview_test PROPERTIES TIMEOUT 30
            ENVIRONMENT "MLT_REPOSITORY=${MLT_PREFIX}/lib/mlt;MLT_DATA=${MLT_PREFIX}/share/mlt")
        add_executable(editroom_media_profile EXCLUDE_FROM_ALL tests/media_profile.c)
        target_link_libraries(editroom_media_profile PRIVATE editroom_core PkgConfig::MLT)
    endif()
    add_executable(editroom_loudness_test tests/loudness.c)
    target_link_libraries(editroom_loudness_test PRIVATE editroom_core)
    add_test(NAME editroom_loudness_test COMMAND editroom_loudness_test)
    set_tests_properties(editroom_loudness_test PROPERTIES TIMEOUT 30)
    add_executable(editroom_audio_waveform_cache_test tests/audio_waveform_cache.c)
    target_link_libraries(editroom_audio_waveform_cache_test PRIVATE editroom_core)
    add_test(NAME editroom_audio_waveform_cache_test COMMAND editroom_audio_waveform_cache_test)
    set_tests_properties(editroom_audio_waveform_cache_test PROPERTIES TIMEOUT 60)
    add_executable(editroom_smoke tests/smoke.c)
    target_link_libraries(editroom_smoke PRIVATE editroom_core)
    add_executable(editroom_export_formats tests/export_formats.c)
    target_link_libraries(editroom_export_formats PRIVATE editroom_core)
    add_executable(editroom_track_test tests/track_edit.c)
    target_link_libraries(editroom_track_test PRIVATE editroom_core)
    add_test(NAME editroom_track_test COMMAND editroom_track_test)
    add_executable(editroom_ripple_test tests/ripple_edit.c)
    target_link_libraries(editroom_ripple_test PRIVATE editroom_core)
    add_test(NAME editroom_ripple_test COMMAND editroom_ripple_test)
    add_executable(editroom_fcpxml_test tests/fcpxml.c)
    target_link_libraries(editroom_fcpxml_test PRIVATE editroom_core)
    add_test(NAME editroom_fcpxml_test COMMAND editroom_fcpxml_test)
    add_executable(editroom_relink_test tests/relink.c)
    target_link_libraries(editroom_relink_test PRIVATE editroom_core)
    add_test(NAME editroom_relink_test COMMAND editroom_relink_test)
    add_executable(editroom_clipboard_test tests/clipboard.c)
    target_link_libraries(editroom_clipboard_test PRIVATE editroom_core)
    add_test(NAME editroom_clipboard_test COMMAND editroom_clipboard_test)
    add_executable(editroom_library_test tests/media_library.c)
    target_link_libraries(editroom_library_test PRIVATE editroom_core)
    add_test(NAME editroom_library_test COMMAND editroom_library_test)
    add_executable(editroom_windows_update_test tests/windows_update.c)
    target_link_libraries(editroom_windows_update_test PRIVATE editroom_core)
    add_test(NAME editroom_windows_update_test COMMAND editroom_windows_update_test)
    add_executable(editroom_mcp_test tests/mcp_server.c)
    target_link_libraries(editroom_mcp_test PRIVATE editroom_core)
    add_executable(editroom_mcp_analysis_test tests/mcp_analysis.c)
    target_link_libraries(editroom_mcp_analysis_test PRIVATE editroom_core)
    add_test(NAME editroom_mcp_analysis_test COMMAND editroom_mcp_analysis_test)
    set_tests_properties(editroom_mcp_analysis_test PROPERTIES TIMEOUT 15)
    if(ER_BUILD_GTK)
        add_test(NAME editroom_gtk_mcp COMMAND editroom_mcp_test $<TARGET_FILE:editroom>)
        set_tests_properties(editroom_gtk_mcp PROPERTIES TIMEOUT 30)
    endif()
    if(ER_BUILD_QT)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        target_sources(editroom_qt PRIVATE tests/qt_i18n_probe.cpp)
        target_compile_definitions(editroom_qt PRIVATE ER_UI_TESTING=1)
        add_test(NAME editroom_translation_catalogs COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/scripts/update-translations.py" --check)
        foreach(language zh_CN en_US)
            add_test(NAME editroom_qt_i18n_${language} COMMAND editroom_qt --smoke-test
                --ui-test-output "${CMAKE_CURRENT_BINARY_DIR}/i18n-evidence")
            set_tests_properties(editroom_qt_i18n_${language} PROPERTIES TIMEOUT 45
                ENVIRONMENT "EDITROOM_LANGUAGE=${language};QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;SDL_AUDIODRIVER=dummy")
            if(ER_WINDOWS_RELEASE)
                set_property(TEST editroom_qt_i18n_${language} APPEND PROPERTY ENVIRONMENT
                    "MLT_REPOSITORY=${MLT_PREFIX}/lib/mlt" "MLT_DATA=${MLT_PREFIX}/share/mlt")
            endif()
        endforeach()
        add_executable(editroom_qt_history_test tests/qt_history.cpp)
        target_link_libraries(editroom_qt_history_test PRIVATE editroom_qt_controller)
        add_test(NAME editroom_qt_history_test COMMAND editroom_qt_history_test)
        set_tests_properties(editroom_qt_history_test PROPERTIES TIMEOUT 120
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_FORCE_STDERR_LOGGING=1;SDL_AUDIODRIVER=dummy")
        qt_add_executable(editroom_qt_project_roundtrip tests/qt_project_roundtrip.cpp)
        set_target_properties(editroom_qt_project_roundtrip PROPERTIES QT_QML_MODULE_NO_IMPORT_SCAN TRUE)
        target_link_libraries(editroom_qt_project_roundtrip PRIVATE editroom_qt_controller)
        foreach(project_case interop drive unc relative optional)
            add_test(NAME editroom_project_${project_case} COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/project_compatibility.py"
                --runner $<TARGET_FILE:editroom_qt_project_roundtrip> --case ${project_case})
            set_tests_properties(editroom_project_${project_case} PROPERTIES TIMEOUT 120
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;SDL_AUDIODRIVER=dummy;SDL_AUDIO_DRIVER=dummy")
        endforeach()
        find_program(SWIFTC_PROGRAM NAMES swiftc)
        if(SWIFTC_PROGRAM)
            add_test(NAME editroom_project_swift_reference COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/swift_project_reference.py"
                --root "${CMAKE_CURRENT_SOURCE_DIR}" --work "${CMAKE_CURRENT_BINARY_DIR}/swift-reference"
                --runner $<TARGET_FILE:editroom_qt_project_roundtrip> --swiftc "${SWIFTC_PROGRAM}")
            set_tests_properties(editroom_project_swift_reference PROPERTIES TIMEOUT 180
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;SDL_AUDIODRIVER=dummy;SDL_AUDIO_DRIVER=dummy")
        endif()
        add_test(NAME editroom_qt_window_smoke COMMAND editroom_qt --smoke-test)
        set_tests_properties(editroom_qt_window_smoke PROPERTIES TIMEOUT 15)
        add_test(NAME editroom_qt_mcp COMMAND editroom_mcp_test $<TARGET_FILE:editroom_qt>)
        set_tests_properties(editroom_qt_mcp PROPERTIES TIMEOUT 30)
        add_executable(editroom_qt_workspace_test tests/qt_workspace.cpp)
        target_link_libraries(editroom_qt_workspace_test PRIVATE editroom_qt_controller)
        set_target_properties(editroom_qt_workspace_test PROPERTIES
            CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
        add_test(NAME editroom_qt_workspace_test COMMAND editroom_qt_workspace_test)
        set_tests_properties(editroom_qt_workspace_test PROPERTIES TIMEOUT 35)
        add_executable(editroom_qt_export_queue_test tests/qt_export_queue.cpp)
        target_link_libraries(editroom_qt_export_queue_test PRIVATE editroom_qt_controller)
        set_target_properties(editroom_qt_export_queue_test PROPERTIES
            CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
        add_test(NAME editroom_qt_export_queue_test COMMAND editroom_qt_export_queue_test)
        set_tests_properties(editroom_qt_export_queue_test PROPERTIES TIMEOUT 60)
        add_executable(editroom_qt_audio_scrub_test tests/qt_audio_scrub.cpp)
        target_link_libraries(editroom_qt_audio_scrub_test PRIVATE editroom_qt_controller SDL2::SDL2)
        add_test(NAME editroom_qt_audio_scrub_test COMMAND editroom_qt_audio_scrub_test)
        set_tests_properties(editroom_qt_audio_scrub_test PROPERTIES TIMEOUT 45
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;SDL_AUDIODRIVER=dummy")
        if(WIN32)
            add_test(NAME editroom_qt_audio_scrub_output COMMAND editroom_qt_audio_scrub_test --disk)
            set_tests_properties(editroom_qt_audio_scrub_output PROPERTIES TIMEOUT 30
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
        endif()
        add_executable(editroom_qt_updates_test tests/qt_updates.cpp)
        target_link_libraries(editroom_qt_updates_test PRIVATE editroom_qt_controller Qt6::Network)
        set_target_properties(editroom_qt_updates_test PROPERTIES
            CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
        add_test(NAME editroom_qt_updates_test COMMAND editroom_qt_updates_test)
        set_tests_properties(editroom_qt_updates_test PROPERTIES TIMEOUT 60)
        add_executable(editroom_qt_transcription_test tests/qt_transcription.cpp)
        target_link_libraries(editroom_qt_transcription_test PRIVATE editroom_qt_controller)
        set(ER_TEST_WHISPER_CLI "" CACHE FILEPATH "whisper-cli for the optional offline speech regression")
        set(ER_TEST_WHISPER_MODEL "" CACHE FILEPATH "Whisper model for the optional offline speech regression")
        set(ER_TEST_SPEECH_FIXTURE "" CACHE FILEPATH "Delayed English speech fixture for the offline speech regression")
        if(ER_TEST_WHISPER_CLI AND ER_TEST_WHISPER_MODEL AND ER_TEST_SPEECH_FIXTURE)
            add_test(NAME editroom_qt_transcription_test COMMAND editroom_qt_transcription_test
                "${ER_TEST_WHISPER_CLI}" "${ER_TEST_WHISPER_MODEL}" "${ER_TEST_SPEECH_FIXTURE}")
            set_tests_properties(editroom_qt_transcription_test PROPERTIES TIMEOUT 120)
            add_executable(editroom_qt_mcp_transcription_test tests/qt_mcp_transcription.cpp)
            target_link_libraries(editroom_qt_mcp_transcription_test PRIVATE editroom_qt_controller Qt6::Network)
            set_target_properties(editroom_qt_mcp_transcription_test PROPERTIES
                CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
            add_dependencies(editroom_qt_mcp_transcription_test editroom_qt)
            add_test(NAME editroom_qt_mcp_transcription_test COMMAND editroom_qt_mcp_transcription_test
                "${ER_TEST_WHISPER_CLI}" "${ER_TEST_WHISPER_MODEL}" "${ER_TEST_SPEECH_FIXTURE}" $<TARGET_FILE:editroom_qt>)
            set_tests_properties(editroom_qt_mcp_transcription_test PROPERTIES TIMEOUT 120
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QT_FORCE_STDERR_LOGGING=1;SDL_AUDIODRIVER=dummy")
            if(ER_WINDOWS_RELEASE)
                set_property(TEST editroom_qt_mcp_transcription_test APPEND PROPERTY ENVIRONMENT
                    "MLT_REPOSITORY=${MLT_PREFIX}/lib/mlt" "MLT_DATA=${MLT_PREFIX}/share/mlt")
            endif()
        endif()
        if(ER_WINDOWS_RELEASE)
            set_property(TEST editroom_qt_export_queue_test editroom_qt_audio_scrub_test
                editroom_qt_audio_scrub_output APPEND PROPERTY ENVIRONMENT
                "MLT_REPOSITORY=${MLT_PREFIX}/lib/mlt" "MLT_DATA=${MLT_PREFIX}/share/mlt")
        endif()
        if(WIN32)
            qt_add_executable(editroom_qt_magic_test tests/qt_magic.cpp)
            target_link_libraries(editroom_qt_magic_test PRIVATE editroom_qt_controller)
            add_test(NAME editroom_qt_magic_test COMMAND editroom_qt_magic_test)
            set_tests_properties(editroom_qt_magic_test PROPERTIES TIMEOUT 120
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_FORCE_STDERR_LOGGING=1;SDL_AUDIODRIVER=dummy")
            if(ER_WINDOWS_RELEASE)
                set_property(TEST editroom_qt_magic_test APPEND PROPERTY ENVIRONMENT
                    "MLT_REPOSITORY=${MLT_PREFIX}/lib/mlt" "MLT_DATA=${MLT_PREFIX}/share/mlt")
            endif()
            qt_add_executable(editroom_qt_agent_connect_test tests/qt_agent_connect.cpp)
            target_link_libraries(editroom_qt_agent_connect_test PRIVATE editroom_qt_controller)
            add_dependencies(editroom_qt_agent_connect_test editroom_qt)
            add_test(NAME editroom_qt_agent_connect_test COMMAND editroom_qt_agent_connect_test $<TARGET_FILE:editroom_qt>)
            set_tests_properties(editroom_qt_agent_connect_test PROPERTIES TIMEOUT 120
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_FORCE_STDERR_LOGGING=1")
            pkg_check_modules(PORTABLE_ARCHIVE REQUIRED IMPORTED_TARGET libarchive)
            add_executable(editroom_qt_portable_update_test
                qt/portable_update.cpp qt/portable_update.hpp tests/qt_portable_update.cpp)
            target_include_directories(editroom_qt_portable_update_test PRIVATE qt)
            target_link_libraries(editroom_qt_portable_update_test PRIVATE Qt6::Core PkgConfig::PORTABLE_ARCHIVE)
            set_target_properties(editroom_qt_portable_update_test PROPERTIES
                CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
            add_test(NAME editroom_qt_portable_update_test COMMAND editroom_qt_portable_update_test)
            set_tests_properties(editroom_qt_portable_update_test PROPERTIES TIMEOUT 60)
        endif()
    endif()
    if(NOT ER_BUILD_GTK AND NOT ER_BUILD_QT)
        add_test(NAME editroom_mcp_http COMMAND editroom_mcp_test)
        set_tests_properties(editroom_mcp_http PROPERTIES TIMEOUT 30)
    endif()
    find_program(FFMPEG_PROGRAM NAMES ffmpeg)
    if(FFMPEG_PROGRAM)
        set(ER_TEST_FIXTURE_FFMPEG "${FFMPEG_PROGRAM}" CACHE FILEPATH
            "FFmpeg with libx264/libx265 for test-only long GOP fixtures; never deployed")
        if(ER_BUILD_QT)
            qt_add_executable(editroom_qt_media_analysis_test tests/qt_media_analysis.cpp)
            target_link_libraries(editroom_qt_media_analysis_test PRIVATE editroom_qt_controller)
            add_test(NAME editroom_qt_media_analysis_test COMMAND editroom_qt_media_analysis_test
                "${FFMPEG_PROGRAM}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/analysis/nasa-astronaut.jpg")
            qt_add_executable(editroom_qt_mcp_analysis_test tests/qt_mcp_analysis.cpp)
            target_link_libraries(editroom_qt_mcp_analysis_test PRIVATE editroom_qt_controller)
            add_dependencies(editroom_qt_mcp_analysis_test editroom_qt)
            add_test(NAME editroom_qt_mcp_analysis_test COMMAND editroom_qt_mcp_analysis_test
                "${FFMPEG_PROGRAM}" $<TARGET_FILE:editroom_qt>
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/analysis/nasa-astronaut.jpg")
            set_tests_properties(editroom_qt_media_analysis_test editroom_qt_mcp_analysis_test PROPERTIES TIMEOUT 180
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QT_FORCE_STDERR_LOGGING=1;SDL_AUDIODRIVER=dummy")
            if(ER_WINDOWS_RELEASE)
                set_property(TEST editroom_qt_media_analysis_test editroom_qt_mcp_analysis_test APPEND PROPERTY ENVIRONMENT
                    "MLT_REPOSITORY=${MLT_PREFIX}/lib/mlt" "MLT_DATA=${MLT_PREFIX}/share/mlt")
            endif()
            if(WIN32)
                qt_add_executable(editroom_qt_scene_search_test tests/qt_scene_search.cpp)
                target_link_libraries(editroom_qt_scene_search_test PRIVATE editroom_qt_controller)
                add_test(NAME editroom_qt_scene_search_test COMMAND editroom_qt_scene_search_test
                    "${FFMPEG_PROGRAM}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/analysis/nasa-astronaut.jpg")
                set_tests_properties(editroom_qt_scene_search_test PROPERTIES TIMEOUT 180
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QT_FORCE_STDERR_LOGGING=1;SDL_AUDIODRIVER=dummy")
                if(ER_WINDOWS_RELEASE)
                    set_property(TEST editroom_qt_scene_search_test APPEND PROPERTY ENVIRONMENT
                        "MLT_REPOSITORY=${MLT_PREFIX}/lib/mlt" "MLT_DATA=${MLT_PREFIX}/share/mlt")
                endif()
            endif()
            add_executable(editroom_qt_long_gop_test tests/qt_long_gop.cpp)
            target_link_libraries(editroom_qt_long_gop_test PRIVATE editroom_qt_controller)
            if(WIN32)
                target_link_libraries(editroom_qt_long_gop_test PRIVATE psapi)
            endif()
            foreach(mode IN ITEMS sd uhd)
                add_test(NAME editroom_qt_long_gop_${mode} COMMAND editroom_qt_long_gop_test
                    "${ER_TEST_FIXTURE_FFMPEG}" "${CMAKE_COMMAND}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/make-long-gop.cmake"
                    "${CMAKE_CURRENT_BINARY_DIR}/stage4-${mode}" "${mode}")
                set_tests_properties(editroom_qt_long_gop_${mode} PROPERTIES TIMEOUT 900 LABELS "stage4"
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QT_FORCE_STDERR_LOGGING=1;SDL_AUDIODRIVER=dummy;SDL_AUDIO_DRIVER=dummy")
                if(ER_WINDOWS_RELEASE)
                    set_property(TEST editroom_qt_long_gop_${mode} APPEND PROPERTY ENVIRONMENT
                        "MLT_REPOSITORY=${MLT_PREFIX}/lib/mlt" "MLT_DATA=${MLT_PREFIX}/share/mlt")
                endif()
            endforeach()
            add_executable(editroom_qt_edit_parity_test tests/qt_edit_parity.cpp)
            target_link_libraries(editroom_qt_edit_parity_test PRIVATE editroom_qt_controller)
            add_test(NAME editroom_qt_edit_parity_test COMMAND editroom_qt_edit_parity_test
                "${ER_TEST_FIXTURE_FFMPEG}" "${CMAKE_CURRENT_SOURCE_DIR}")
            set_tests_properties(editroom_qt_edit_parity_test PROPERTIES TIMEOUT 180
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;SDL_AUDIODRIVER=dummy")
            if(ER_WINDOWS_RELEASE)
                set_property(TEST editroom_qt_edit_parity_test APPEND PROPERTY ENVIRONMENT
                    "MLT_REPOSITORY=${MLT_PREFIX}/lib/mlt" "MLT_DATA=${MLT_PREFIX}/share/mlt")
            endif()
            add_executable(editroom_qt_tests tests/qt_integration.cpp)
            target_link_libraries(editroom_qt_tests PRIVATE editroom_qt_controller Qt6::Network)
            set_target_properties(editroom_qt_tests PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
            add_test(NAME editroom_qt_integration COMMAND editroom_qt_tests
                "${FFMPEG_PROGRAM}" $<TARGET_FILE:editroom_qt>)
            add_executable(editroom_qt_mcp_export_test tests/qt_mcp_export.cpp)
            target_link_libraries(editroom_qt_mcp_export_test PRIVATE editroom_qt_controller Qt6::Network)
            set_target_properties(editroom_qt_mcp_export_test PROPERTIES
                CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
            add_test(NAME editroom_qt_mcp_export_test COMMAND editroom_qt_mcp_export_test
                "${FFMPEG_PROGRAM}" $<TARGET_FILE:editroom_qt>)
            add_executable(editroom_qt_mcp_images_test tests/qt_mcp_images.cpp)
            target_link_libraries(editroom_qt_mcp_images_test PRIVATE editroom_qt_controller Qt6::Network)
            set_target_properties(editroom_qt_mcp_images_test PROPERTIES
                CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
            add_test(NAME editroom_qt_mcp_images_test COMMAND editroom_qt_mcp_images_test
                "${FFMPEG_PROGRAM}" $<TARGET_FILE:editroom_qt>)
            add_executable(editroom_qt_mcp_timeline_test tests/qt_mcp_timeline.cpp)
            target_link_libraries(editroom_qt_mcp_timeline_test PRIVATE editroom_qt_controller Qt6::Network)
            set_target_properties(editroom_qt_mcp_timeline_test PROPERTIES
                CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
            add_test(NAME editroom_qt_mcp_timeline_test COMMAND editroom_qt_mcp_timeline_test
                "${FFMPEG_PROGRAM}" $<TARGET_FILE:editroom_qt>)
            add_executable(editroom_qt_mcp_project_test tests/qt_mcp_project.cpp)
            target_link_libraries(editroom_qt_mcp_project_test PRIVATE editroom_qt_controller Qt6::Network)
            set_target_properties(editroom_qt_mcp_project_test PROPERTIES
                CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
            add_test(NAME editroom_qt_mcp_project_test COMMAND editroom_qt_mcp_project_test
                "${FFMPEG_PROGRAM}" $<TARGET_FILE:editroom_qt>)
            add_executable(editroom_qt_mcp_edits_test tests/qt_mcp_edits.cpp)
            target_link_libraries(editroom_qt_mcp_edits_test PRIVATE editroom_qt_controller Qt6::Network)
            set_target_properties(editroom_qt_mcp_edits_test PROPERTIES
                CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
            add_test(NAME editroom_qt_mcp_edits_test COMMAND editroom_qt_mcp_edits_test
                "${FFMPEG_PROGRAM}" $<TARGET_FILE:editroom_qt>)
            qt_add_executable(editroom_qt_mcp_effects_test tests/qt_mcp_effects.cpp)
            target_link_libraries(editroom_qt_mcp_effects_test PRIVATE editroom_qt_controller Qt6::Network)
            set_target_properties(editroom_qt_mcp_effects_test PROPERTIES
                CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
            add_dependencies(editroom_qt_mcp_effects_test editroom_qt)
            add_test(NAME editroom_qt_mcp_effects_test COMMAND editroom_qt_mcp_effects_test
                "${FFMPEG_PROGRAM}" $<TARGET_FILE:editroom_qt>)
            qt_add_executable(editroom_qt_mcp_auto_edit_test tests/qt_mcp_auto_edit.cpp)
            target_link_libraries(editroom_qt_mcp_auto_edit_test PRIVATE editroom_qt_controller)
            add_dependencies(editroom_qt_mcp_auto_edit_test editroom_qt)
            add_test(NAME editroom_qt_mcp_auto_edit_test COMMAND editroom_qt_mcp_auto_edit_test
                "${FFMPEG_PROGRAM}" $<TARGET_FILE:editroom_qt>)
            add_test(NAME editroom_qt_format_check COMMAND "${CMAKE_COMMAND}"
                "-DEDITROOM_PROGRAM=$<TARGET_FILE:editroom_qt>" "-DFFMPEG_PROGRAM=${FFMPEG_PROGRAM}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/format_check.cmake")
            set_tests_properties(editroom_qt_integration editroom_qt_mcp_export_test
                editroom_qt_mcp_images_test editroom_qt_mcp_timeline_test editroom_qt_mcp_project_test
                editroom_qt_mcp_edits_test editroom_qt_mcp_effects_test editroom_qt_mcp_auto_edit_test
                PROPERTIES TIMEOUT 120
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QT_FORCE_STDERR_LOGGING=1;SDL_AUDIODRIVER=dummy")
            set_tests_properties(editroom_qt_format_check PROPERTIES TIMEOUT 120)
            add_executable(editroom_qt_scrubbing_test tests/qt_scrubbing.cpp)
            target_link_libraries(editroom_qt_scrubbing_test PRIVATE editroom_qt_controller)
            add_test(NAME editroom_qt_scrubbing_test COMMAND editroom_qt_scrubbing_test "${FFMPEG_PROGRAM}")
            add_executable(editroom_qt_scrub_cache_test tests/qt_scrub_cache.cpp)
            target_link_libraries(editroom_qt_scrub_cache_test PRIVATE editroom_qt_controller)
            add_test(NAME editroom_qt_scrub_cache_test COMMAND editroom_qt_scrub_cache_test "${FFMPEG_PROGRAM}")
            add_executable(editroom_qt_media_watch_test tests/qt_media_watch.cpp)
            target_link_libraries(editroom_qt_media_watch_test PRIVATE editroom_qt_controller)
            add_test(NAME editroom_qt_media_watch_test COMMAND editroom_qt_media_watch_test "${FFMPEG_PROGRAM}")
            add_executable(editroom_qt_media_edit_test tests/qt_media_edit.cpp)
            target_link_libraries(editroom_qt_media_edit_test PRIVATE editroom_qt_controller)
            add_test(NAME editroom_qt_media_edit_test COMMAND editroom_qt_media_edit_test "${FFMPEG_PROGRAM}")
            add_executable(editroom_qt_source_preview_test tests/qt_source_preview.cpp)
            target_link_libraries(editroom_qt_source_preview_test PRIVATE editroom_qt_controller)
            add_test(NAME editroom_qt_source_preview_test COMMAND editroom_qt_source_preview_test "${FFMPEG_PROGRAM}")
            set_tests_properties(editroom_qt_scrubbing_test editroom_qt_scrub_cache_test
                editroom_qt_media_watch_test editroom_qt_media_edit_test
                editroom_qt_source_preview_test PROPERTIES TIMEOUT 120
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QT_FORCE_STDERR_LOGGING=1;SDL_AUDIODRIVER=dummy")
            if(ER_WINDOWS_RELEASE)
                set_property(TEST editroom_qt_integration editroom_qt_mcp_export_test editroom_qt_mcp_images_test
                    editroom_qt_mcp_timeline_test editroom_qt_mcp_project_test editroom_qt_mcp_edits_test
                    editroom_qt_mcp_effects_test editroom_qt_mcp_auto_edit_test
                    editroom_qt_format_check
                    editroom_qt_scrubbing_test editroom_qt_scrub_cache_test editroom_qt_media_edit_test
                    editroom_qt_media_watch_test editroom_qt_source_preview_test APPEND PROPERTY ENVIRONMENT
                    "MLT_REPOSITORY=${MLT_PREFIX}/lib/mlt" "MLT_DATA=${MLT_PREFIX}/share/mlt")
            endif()
        endif()
        if(ER_BUILD_GTK)
            add_test(NAME editroom_format_check COMMAND "${CMAKE_COMMAND}"
                "-DEDITROOM_PROGRAM=$<TARGET_FILE:editroom>" "-DFFMPEG_PROGRAM=${FFMPEG_PROGRAM}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/format_check.cmake")
            set_tests_properties(editroom_format_check PROPERTIES TIMEOUT 120)
        endif()
        add_test(NAME editroom_smoke COMMAND editroom_smoke "${FFMPEG_PROGRAM}")
        set_tests_properties(editroom_smoke PROPERTIES TIMEOUT 120 ENVIRONMENT "SDL_AUDIODRIVER=dummy")
        add_test(NAME editroom_export_formats COMMAND editroom_export_formats "${FFMPEG_PROGRAM}")
        set_tests_properties(editroom_export_formats PROPERTIES TIMEOUT 120)
        add_executable(editroom_fade_test tests/fades.c)
        target_link_libraries(editroom_fade_test PRIVATE editroom_core)
        add_test(NAME editroom_fade_test COMMAND editroom_fade_test "${FFMPEG_PROGRAM}")
        set_tests_properties(editroom_fade_test PROPERTIES TIMEOUT 120)
        add_executable(editroom_color_grade_test tests/grade.c)
        target_link_libraries(editroom_color_grade_test PRIVATE editroom_core)
        add_test(NAME editroom_color_grade_test COMMAND editroom_color_grade_test "${FFMPEG_PROGRAM}")
        set_tests_properties(editroom_color_grade_test PROPERTIES TIMEOUT 120)
        add_executable(editroom_caption_test tests/captions.c)
        target_link_libraries(editroom_caption_test PRIVATE editroom_core)
        add_test(NAME editroom_caption_test COMMAND editroom_caption_test "${FFMPEG_PROGRAM}")
        set_tests_properties(editroom_caption_test PROPERTIES TIMEOUT 120)
        add_executable(editroom_clip_time_test tests/clip_time.c)
        target_link_libraries(editroom_clip_time_test PRIVATE editroom_core)
        add_test(NAME editroom_clip_time_test COMMAND editroom_clip_time_test "${FFMPEG_PROGRAM}")
        set_tests_properties(editroom_clip_time_test PROPERTIES TIMEOUT 120)
        add_executable(editroom_scrub_proxy_test tests/scrub_proxy.c)
        target_link_libraries(editroom_scrub_proxy_test PRIVATE editroom_core)
        add_test(NAME editroom_scrub_proxy_test COMMAND editroom_scrub_proxy_test "${FFMPEG_PROGRAM}")
        set_tests_properties(editroom_scrub_proxy_test PROPERTIES TIMEOUT 120)
        add_executable(editroom_scrub_audio_test tests/scrub_audio.c)
        target_link_libraries(editroom_scrub_audio_test PRIVATE editroom_core)
        add_test(NAME editroom_scrub_audio_test COMMAND editroom_scrub_audio_test "${FFMPEG_PROGRAM}")
        set_tests_properties(editroom_scrub_audio_test PROPERTIES TIMEOUT 60)
        add_executable(editroom_audio_waveform_test tests/audio_waveform.c)
        target_link_libraries(editroom_audio_waveform_test PRIVATE editroom_core)
        add_test(NAME editroom_audio_waveform_test COMMAND editroom_audio_waveform_test "${FFMPEG_PROGRAM}")
        add_executable(editroom_audio_duck_test tests/audio_duck.c)
        target_link_libraries(editroom_audio_duck_test PRIVATE editroom_core)
        add_test(NAME editroom_audio_duck_test COMMAND editroom_audio_duck_test "${FFMPEG_PROGRAM}")
        set_tests_properties(editroom_audio_waveform_test editroom_audio_duck_test PROPERTIES TIMEOUT 60)
        add_executable(editroom_export_loudness_test tests/export_loudness.c)
        target_link_libraries(editroom_export_loudness_test PRIVATE editroom_core)
        add_test(NAME editroom_export_loudness_test COMMAND editroom_export_loudness_test "${FFMPEG_PROGRAM}")
        set_tests_properties(editroom_export_loudness_test PROPERTIES TIMEOUT 120)
        add_executable(editroom_source_frames_test tests/source_frames.c)
        target_link_libraries(editroom_source_frames_test PRIVATE editroom_core)
        add_test(NAME editroom_source_frames_test COMMAND editroom_source_frames_test "${FFMPEG_PROGRAM}")
        set_tests_properties(editroom_source_frames_test PROPERTIES TIMEOUT 90)
        if(WIN32)
            add_test(NAME editroom_timeline_color_test COMMAND editroom_source_frames_test "${FFMPEG_PROGRAM}" --timeline)
            set_tests_properties(editroom_timeline_color_test PROPERTIES TIMEOUT 150 ENVIRONMENT "SDL_AUDIODRIVER=dummy")
        endif()
        add_test(NAME editroom_relink_media COMMAND editroom_relink_test --media "${FFMPEG_PROGRAM}")
        set_tests_properties(editroom_relink_media PROPERTIES TIMEOUT 120)
        if(ER_WINDOWS_RELEASE)
            set_property(TEST editroom_timeline_color_test APPEND PROPERTY ENVIRONMENT
                "MLT_REPOSITORY=${MLT_PREFIX}/lib/mlt" "MLT_DATA=${MLT_PREFIX}/share/mlt")
            set_property(TEST editroom_smoke editroom_export_formats editroom_fade_test
                editroom_clip_time_test editroom_scrub_proxy_test editroom_scrub_audio_test editroom_relink_media
                editroom_audio_waveform_test editroom_audio_duck_test
                editroom_export_loudness_test
                editroom_color_grade_test editroom_caption_test
                APPEND PROPERTY ENVIRONMENT
                "MLT_REPOSITORY=${MLT_PREFIX}/lib/mlt" "MLT_DATA=${MLT_PREFIX}/share/mlt")
            if(ER_BUILD_GTK)
                set_property(TEST editroom_format_check APPEND PROPERTY ENVIRONMENT
                    "MLT_REPOSITORY=${MLT_PREFIX}/lib/mlt" "MLT_DATA=${MLT_PREFIX}/share/mlt")
            endif()
        endif()
    endif()
endif()

# Qt's standard setup applies to later targets too; C-only regressions do not
# use moc/uic and must remain buildable without linking any Qt library.
get_directory_property(editroom_targets BUILDSYSTEM_TARGETS)
foreach(target IN LISTS editroom_targets)
    # These C++ fixtures do not ship QML. Scanning their repository root also
    # walks local media builds and source archives; only the app needs deployment scans.
    if(target MATCHES "^editroom_qt_" AND NOT target STREQUAL "editroom_qt")
        set_target_properties(${target} PROPERTIES QT_QML_MODULE_NO_IMPORT_SCAN TRUE)
    endif()
    get_target_property(target_linker_language ${target} LINKER_LANGUAGE)
    get_target_property(target_sources ${target} SOURCES)
    if(target_linker_language STREQUAL "C" OR
       (target_sources AND NOT "${target_sources}" MATCHES "[.](cpp|hpp|cc|cxx|hxx)($|;)"))
        set_target_properties(${target} PROPERTIES AUTOMOC OFF AUTOUIC OFF)
    endif()
endforeach()

if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    foreach(target editroom_core editroom editroom_smoke editroom_export_formats editroom_track_test
                   editroom_ripple_test editroom_fcpxml_test editroom_fade_test editroom_relink_test
                   editroom_clipboard_test editroom_library_test editroom_clip_time_test
                   editroom_windows_update_test editroom_mcp_test editroom_color_grade_test editroom_caption_test
                   editroom_scrub_proxy_test editroom_scrub_audio_test editroom_audio_waveform_test
                   editroom_audio_duck_test editroom_loudness_test editroom_export_loudness_test
                   editroom_audio_waveform_cache_test editroom_source_frames_test)
        if(TARGET ${target})
            target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall;-Wextra;-Wpedantic>)
        endif()
    endforeach()
endif()
