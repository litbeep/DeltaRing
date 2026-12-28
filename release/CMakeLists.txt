set(DELTARING_COMMON_SOURCES
    common/Version.cpp
    common/Signature.cpp
    common/Manifest.cpp
    common/Http.cpp
    common/Update.cpp
)

set(DELTARING_COMMON_HEADERS
    common/Version.h
    common/PublicKey.h
    common/Signature.h
    common/Manifest.h
    common/Http.h
    common/Update.h
)

function(deltaring_configure_common target_name)
    add_library(${target_name} STATIC ${DELTARING_COMMON_SOURCES} ${DELTARING_COMMON_HEADERS})
    target_include_directories(${target_name} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_features(${target_name} PUBLIC cxx_std_17)
    target_compile_definitions(${target_name} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    set_target_properties(${target_name} PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded"
    )
    if (MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /EHsc /utf-8)
    endif()
    target_link_libraries(${target_name} PUBLIC winhttp bcrypt crypt32 version)
endfunction()

deltaring_configure_common(deltaring_common)

deltaring_configure_common(deltaring_common_test)
target_compile_definitions(deltaring_common_test PUBLIC DELTARING_TEST_UPDATE)

function(deltaring_set_flat_output target_name out_dir)
    set_target_properties(${target_name} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${out_dir}"
        LIBRARY_OUTPUT_DIRECTORY "${out_dir}"
        ARCHIVE_OUTPUT_DIRECTORY "${out_dir}"
        RUNTIME_OUTPUT_DIRECTORY_DEBUG "${out_dir}"
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${out_dir}"
        RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${out_dir}"
        RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${out_dir}"
    )
endfunction()

set(DELTARING_LOADER_SOURCES
    loader/Loader.cpp
    loader/Exports.cpp
    loader/Window.cpp
    loader/Log.cpp
)

set(DELTARING_LOADER_HEADERS
    loader/Window.h
    loader/Log.h
)

# Loader version resource ("DeltaRing loader")
set(DELTARING_FILE_TYPE "VFT_DLL")
set(DELTARING_FILE_DESCRIPTION "DeltaRing loader")
set(DELTARING_ORIGINAL_FILENAME "WTSAPI32.dll")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/version.rc.in"
               "${CMAKE_BINARY_DIR}/deltaring_loader_version.rc" @ONLY)

function(deltaring_configure_loader target_name common_lib out_dir)
    add_library(${target_name} SHARED
        ${DELTARING_LOADER_SOURCES}
        ${DELTARING_LOADER_HEADERS}
        "${CMAKE_BINARY_DIR}/deltaring_loader_version.rc"
    )
    target_include_directories(${target_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_features(${target_name} PRIVATE cxx_std_17)
    target_compile_definitions(${target_name} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    set_target_properties(${target_name} PROPERTIES
        OUTPUT_NAME "WTSAPI32"
        MSVC_RUNTIME_LIBRARY "MultiThreaded"
    )
    if (MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /EHsc /utf-8)
    endif()
    target_link_libraries(${target_name} PRIVATE ${common_lib} user32 gdi32 comctl32)
    deltaring_set_flat_output(${target_name} "${out_dir}")
endfunction()

deltaring_configure_loader(loader deltaring_common "${CMAKE_BINARY_DIR}/loader")

deltaring_configure_loader(loader_test deltaring_common_test "${CMAKE_BINARY_DIR}/loader_test")
set_target_properties(loader_test PROPERTIES EXCLUDE_FROM_ALL TRUE)

# End-to-end test helpers (EXCLUDE_FROM_ALL)
add_executable(fake_mcc EXCLUDE_FROM_ALL
    "${CMAKE_SOURCE_DIR}/tests/release_e2e/fake_mcc.cpp"
)
target_compile_features(fake_mcc PRIVATE cxx_std_17)
target_compile_definitions(fake_mcc PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
set_target_properties(fake_mcc PROPERTIES
    OUTPUT_NAME "MCC-Win64-Shipping"
    MSVC_RUNTIME_LIBRARY "MultiThreaded"
)
if (MSVC)
    target_compile_options(fake_mcc PRIVATE /W4 /EHsc /utf-8)
    target_link_options(fake_mcc PRIVATE /ENTRY:FakeEntry)
endif()
target_link_libraries(fake_mcc PRIVATE wtsapi32)
deltaring_set_flat_output(fake_mcc "${CMAKE_BINARY_DIR}/fake")

function(deltaring_add_fake_mod target_name ver_major ver_minor ver_patch out_dir)
    set(DELTARING_VERSION "${ver_major}.${ver_minor}.${ver_patch}")
    set(DELTARING_VERSION_MAJOR "${ver_major}")
    set(DELTARING_VERSION_MINOR "${ver_minor}")
    set(DELTARING_VERSION_PATCH "${ver_patch}")
    set(DELTARING_FILE_TYPE "VFT_DLL")
    set(DELTARING_FILE_DESCRIPTION "DeltaRing")
    set(DELTARING_ORIGINAL_FILENAME "DeltaRing.dll")
    set(rc_file "${CMAKE_BINARY_DIR}/${target_name}_version.rc")
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/version.rc.in" "${rc_file}" @ONLY)

    add_library(${target_name} SHARED EXCLUDE_FROM_ALL
        "${CMAKE_SOURCE_DIR}/tests/release_e2e/fake_mod.cpp"
        "${rc_file}"
    )
    target_compile_features(${target_name} PRIVATE cxx_std_17)
    target_compile_definitions(${target_name} PRIVATE
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
        "FAKE_MOD_VERSION=\"${DELTARING_VERSION}\""
    )
    set_target_properties(${target_name} PROPERTIES
        OUTPUT_NAME "DeltaRing"
        MSVC_RUNTIME_LIBRARY "MultiThreaded"
    )
    if (MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /EHsc /utf-8)
    endif()
    deltaring_set_flat_output(${target_name} "${out_dir}")
endfunction()

deltaring_add_fake_mod(fake_mod_010 0 1 0 "${CMAKE_BINARY_DIR}/fake_mod_010")
deltaring_add_fake_mod(fake_mod_020 0 2 0 "${CMAKE_BINARY_DIR}/fake_mod_020")

add_executable(release_e2e_sign EXCLUDE_FROM_ALL
    "${CMAKE_SOURCE_DIR}/tests/release_e2e/sign_helper.cpp"
)
target_compile_features(release_e2e_sign PRIVATE cxx_std_17)
target_compile_definitions(release_e2e_sign PRIVATE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
)
set_target_properties(release_e2e_sign PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded")
if (MSVC)
    target_compile_options(release_e2e_sign PRIVATE /W4 /EHsc /utf-8)
endif()
target_link_libraries(release_e2e_sign PRIVATE deltaring_common_test crypt32 bcrypt)
deltaring_set_flat_output(release_e2e_sign "${CMAKE_BINARY_DIR}/fake")

# Installer static library (everything except Main and Window)
set(DELTARING_SETUP_SOURCES
    installer/Game.cpp
    installer/State.cpp
    installer/Install.cpp
    installer/Exclusion.cpp
)

set(DELTARING_SETUP_HEADERS
    installer/Game.h
    installer/State.h
    installer/Install.h
    installer/Exclusion.h
    installer/Theme.h
)

function(deltaring_configure_setup_lib target_name common_lib)
    add_library(${target_name} STATIC ${DELTARING_SETUP_SOURCES} ${DELTARING_SETUP_HEADERS})
    target_include_directories(${target_name} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_features(${target_name} PUBLIC cxx_std_17)
    target_compile_definitions(${target_name} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    set_target_properties(${target_name} PROPERTIES
        MSVC_RUNTIME_LIBRARY "MultiThreaded"
    )
    if (MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /EHsc /utf-8)
    endif()
    target_link_libraries(${target_name} PUBLIC ${common_lib} comctl32 shell32 advapi32 crypt32 ole32)
endfunction()

deltaring_configure_setup_lib(deltaring_setup deltaring_common)

deltaring_configure_setup_lib(deltaring_setup_test deltaring_common_test)
target_compile_definitions(deltaring_setup_test PUBLIC DELTARING_TEST_UPDATE)

# Installer version resource ("DeltaRing Setup")
set(DELTARING_FILE_TYPE "VFT_APP")
set(DELTARING_FILE_DESCRIPTION "DeltaRing Setup")
set(DELTARING_ORIGINAL_FILENAME "DeltaRingSetup.exe")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/version.rc.in"
               "${CMAKE_BINARY_DIR}/deltaring_installer_version.rc" @ONLY)

function(deltaring_configure_installer target_name setup_lib out_dir)
    add_executable(${target_name} WIN32
        installer/Main.cpp
        installer/Window.cpp
        installer/Window.h
        installer/Art.cpp
        installer/Art.h
        installer/Art.rc
        installer/app.manifest
        "${CMAKE_BINARY_DIR}/deltaring_installer_version.rc"
    )
    # A changed picture needs a new resource file
    file(GLOB art CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/installer/art/*")
    set_source_files_properties(installer/Art.rc PROPERTIES OBJECT_DEPENDS "${art}")
    target_include_directories(${target_name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_features(${target_name} PRIVATE cxx_std_17)
    target_compile_definitions(${target_name} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    set_target_properties(${target_name} PROPERTIES
        OUTPUT_NAME "DeltaRingSetup"
        MSVC_RUNTIME_LIBRARY "MultiThreaded"
    )
    if (MSVC)
        target_compile_options(${target_name} PRIVATE /W4 /EHsc /utf-8)
    endif()
    target_link_libraries(${target_name} PRIVATE ${setup_lib} user32 gdi32 comctl32 ole32 shell32)
    deltaring_set_flat_output(${target_name} "${out_dir}")
endfunction()

deltaring_configure_installer(installer deltaring_setup "${CMAKE_BINARY_DIR}/installer")

deltaring_configure_installer(installer_test deltaring_setup_test "${CMAKE_BINARY_DIR}/installer_test")
target_link_libraries(installer_test PRIVATE gdiplus)
set_target_properties(installer_test PROPERTIES EXCLUDE_FROM_ALL TRUE)
