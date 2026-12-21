cmake_minimum_required(VERSION 3.25)

# Dependencies come from vcpkg (manifest mode, vcpkg.json). Triplets:
#   Windows: x64-windows-static-v143 (static CRT, the DLL has no runtime dependencies)
#   Linux:   x64-linux (static libraries linked into the shared object)
# The single version number for releases (.github/workflows/release.yml checks the tag against it).
# The release version: the tag must be v<this> (release.yml checks it).
project(xqe_fomod_tool VERSION 0.90 LANGUAGES CXX)

option(FOMOD_BUILD_TOOLS "Build fomod-tool and fomod-test (needs the vcpkg 'tools' feature)" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

find_package(LibXml2 REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(PCRE2 CONFIG REQUIRED COMPONENTS 16BIT)

# ---- embedded XSDs (schemas/, copied unmodified from Vortex's fomod-installer) --------
set(FOMOD_SCHEMA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/schemas")
set(FOMOD_SCHEMAS_CPP "${CMAKE_CURRENT_BINARY_DIR}/generated/schemas.cpp")
file(GLOB FOMOD_SCHEMA_FILES "${FOMOD_SCHEMA_DIR}/*.xsd")
add_custom_command(
    OUTPUT "${FOMOD_SCHEMAS_CPP}"
    COMMAND "${CMAKE_COMMAND}" -DSCHEMA_DIR=${FOMOD_SCHEMA_DIR} -DOUTPUT=${FOMOD_SCHEMAS_CPP}
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedSchemas.cmake"
    DEPENDS ${FOMOD_SCHEMA_FILES} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedSchemas.cmake"
    COMMENT "Embedding XmlScript schemas")

# ---- warnings ---------------------------------------------------------------------------
function(fomod_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /EHsc /Zc:__cplusplus
            /wd4100) # unreferenced parameter (interface overrides)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN _SILENCE_CXX20_U8PATH_DEPRECATION_WARNING)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-deprecated-declarations)
    endif()
endfunction()

# ---- core library -------------------------------------------------------------------------
add_library(fomod_core STATIC
    src/text.cpp
    src/dotnet.cpp
    src/json.cpp
    src/regex.cpp
    src/delegates.cpp
    src/instruction.cpp
    src/xmlscript_model.cpp
    src/xmlscript_loader.cpp
    src/executor.cpp
    src/mod.cpp
    src/installer.cpp
    src/logger.cpp
    src/validator.cpp
    "${FOMOD_SCHEMAS_CPP}")
target_include_directories(fomod_core PUBLIC src include)
target_link_libraries(fomod_core PUBLIC LibXml2::LibXml2 nlohmann_json::nlohmann_json PCRE2::16BIT)
target_compile_definitions(fomod_core PUBLIC PCRE2_CODE_UNIT_WIDTH=16)
fomod_warnings(fomod_core)

# ---- ModInstaller.Native shared library (drop-in for the .NET NativeAOT build) ------------
add_library(ModInstaller.Native SHARED src/bindings.cpp)
target_link_libraries(ModInstaller.Native PRIVATE fomod_core)
set_target_properties(ModInstaller.Native PROPERTIES PREFIX "" OUTPUT_NAME "ModInstaller.Native")
fomod_warnings(ModInstaller.Native)

file(STRINGS src/exports.txt FOMOD_EXPORTS)
if(WIN32)
    set(def "LIBRARY ModInstaller.Native\nEXPORTS\n")
    foreach(sym IN LISTS FOMOD_EXPORTS)
        string(APPEND def "    ${sym}\n")
    endforeach()
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/ModInstaller.Native.def" "${def}")
    target_sources(ModInstaller.Native PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated/ModInstaller.Native.def")
    set(FOMOD_RC_PATCH ${PROJECT_VERSION_PATCH})
    if(NOT FOMOD_RC_PATCH)
        set(FOMOD_RC_PATCH 0)
    endif()
    set(FOMOD_RC_VERSION "${PROJECT_VERSION_MAJOR},${PROJECT_VERSION_MINOR},${FOMOD_RC_PATCH},0")
    configure_file(src/version.rc.in ${CMAKE_CURRENT_BINARY_DIR}/version.rc @ONLY)
    target_sources(ModInstaller.Native PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/version.rc)
else()
    set(map "{\n  global:\n")
    foreach(sym IN LISTS FOMOD_EXPORTS)
        string(APPEND map "    ${sym};\n")
    endforeach()
    string(APPEND map "  local: *;\n};\n")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/generated/exports.map" "${map}")
    set_target_properties(ModInstaller.Native PROPERTIES SUFFIX ".so" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    target_link_options(ModInstaller.Native PRIVATE
        "-Wl,--version-script=${CMAKE_CURRENT_BINARY_DIR}/generated/exports.map"
        -static-libstdc++ -static-libgcc -Wl,--no-undefined -Wl,-z,defs)
endif()

# ---- tools ----------------------------------------------------------------------------------
if(FOMOD_BUILD_TOOLS)
    find_package(LibArchive REQUIRED)

    add_library(fomod_archive STATIC tools/archive.cpp)
    target_include_directories(fomod_archive PUBLIC tools)
    target_link_libraries(fomod_archive PUBLIC fomod_core LibArchive::LibArchive)
    fomod_warnings(fomod_archive)

    add_executable(fomod-tool tools/fomod_tool.cpp tools/project.cpp tools/project_text.cpp tools/analysis.cpp
        tools/infer.cpp tools/plugins.cpp)
    target_link_libraries(fomod-tool PRIVATE fomod_archive)
    target_compile_definitions(fomod-tool PRIVATE FOMOD_TOOL_VERSION="${PROJECT_VERSION}")
    if(WIN32)
        target_link_libraries(fomod-tool PRIVATE shell32)
    else()
        # shipped: no libstdc++/libgcc dependency on the user's distribution
        target_link_options(fomod-tool PRIVATE -static-libstdc++ -static-libgcc)
    endif()
    fomod_warnings(fomod-tool)

    # The test runner loads a ModInstaller.Native library at run time, so the same
    # suite runs against this build and against the .NET reference build.
    add_executable(fomod-test tests/fomod_test.cpp)
    target_link_libraries(fomod-test PRIVATE fomod_archive ${CMAKE_DL_LIBS})
    if(NOT WIN32)
        find_package(Threads REQUIRED)
        target_link_libraries(fomod-test PRIVATE Threads::Threads)
    endif()
    fomod_warnings(fomod-test)
    add_dependencies(fomod-test ModInstaller.Native)

    # ABI edge-case probes, also loading a library at run time (scripts/run-abi-probes.ps1).
    add_executable(fomod-abi-probe tests/abi_probe.cpp)
    target_include_directories(fomod-abi-probe PRIVATE include)
    target_link_libraries(fomod-abi-probe PRIVATE ${CMAKE_DL_LIBS})
    if(NOT WIN32)
        target_link_libraries(fomod-abi-probe PRIVATE Threads::Threads)
    endif()
    fomod_warnings(fomod-abi-probe)
    add_dependencies(fomod-abi-probe ModInstaller.Native)
endif()

install(TARGETS ModInstaller.Native RUNTIME DESTINATION . LIBRARY DESTINATION . ARCHIVE DESTINATION .)
install(FILES include/ModInstaller.Native.h include/FomodValidator.h DESTINATION .)
if(FOMOD_BUILD_TOOLS)
    install(TARGETS fomod-tool RUNTIME DESTINATION .)
endif()
