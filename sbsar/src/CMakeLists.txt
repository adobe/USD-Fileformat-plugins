set(PLUGIN_NAME usdSbsar)
add_library(${PLUGIN_NAME} SHARED ${SRC})

set(SBSAR_EXT_LIST "sbsar;Sbsar;SBSAR" PARENT_SCOPE)

set(PUBLIC_HEADERS
  api.h)

set(SBSAR_ENGINE_BACKEND_SRC sbsarEngine/blend/blendEngineBackend.cpp)

target_sources(${PLUGIN_NAME}
    PRIVATE
    assetPath/assetPathParser.cpp

    assetResolver/sbsarAsset.cpp
    assetResolver/sbsarImage.cpp
    assetResolver/sbsarPackageResolver.cpp
    assetResolver/sbsarResolverCache.cpp

    config/sbsarConfig.cpp
    config/sbsarConfigFactory.cpp
    config/sbsarConfigRegistry.cpp

    ${SBSAR_ENGINE_BACKEND_SRC}
    sbsarEngine/sbsarPackageCache.cpp
    sbsarEngine/sbsarRender.cpp
    sbsarEngine/sbsarRenderThread.cpp
    sbsarEngine/sbsarAssetCache.cpp
    sbsarEngine/sbsarInputImageCache.cpp

    usdGeneration/dictEncoder.cpp
    usdGeneration/sbsarAsm.cpp
    usdGeneration/sbsarLuxDomeLight.cpp
    usdGeneration/sbsarMaterial.cpp
    usdGeneration/sbsarOpenPBR.cpp
    usdGeneration/sbsarSymbolMapper.cpp
    usdGeneration/sbsarUsdPreviewSurface.cpp
    usdGeneration/usdGenerationHelpers.cpp

    sbsarDebug.cpp
    sbsarfileformat.cpp
    tokens.cpp
    ${PUBLIC_HEADERS})


target_include_directories(${PLUGIN_NAME} PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

# target properties
if (CMAKE_CXX_STANDARD)
  set_target_properties(${PLUGIN_NAME} PROPERTIES CXX_STANDARD ${CMAKE_CXX_STANDARD})
else()
  set_target_properties(${PLUGIN_NAME} PROPERTIES CXX_STANDARD 17)
endif()

if (USDSBSAR_FORCE_EXTERNAL_USD)
  set(_boost_include_dir "${_usd_testing_root}/include/boost-1_78")
  set(_pxr_include_dir "${_usd_testing_root}/include")
else()
  set(_boost_include_dir "${PXR_INCLUDE_DIRS}/boost-1_70")
  set(_pxr_include_dir "${PXR_INCLUDE_DIRS}")
endif ()

target_include_directories(${PLUGIN_NAME}
  PRIVATE
    $<BUILD_INTERFACE:${_pxr_include_dir}>
    $<BUILD_INTERFACE:${_boost_include_dir}>
)

target_link_libraries(
        ${PLUGIN_NAME}
        PUBLIC tf
        sdf
        usd
        usdGeom
        usdShade
        usdLux
        usdMedia
        usdRender
        vt
        hio
        ${SUBSTANCE_TARGETS}
        fileformatUtils
)

# ##############################################################################

# Available Substance engines, this is sent to C++ as a ; separated string
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -DUSDSBSAR_SUBSTANCE_ENGINES=\"${USDSBSAR_SUBSTANCE_ENGINES}\"")

# ENGINE SUFFIX
option(USDSBSAR_ENGINE_DLL_SUFFIX
       "Suffix to append to dll's to avoid conflicts" "")

# Configure Engine suffix parameter
if(USDSBSAR_ENGINE_DLL_SUFFIX)
  if(NOT WIN32)
    message(
      FATAL_ERROR "[usd-fileformat/sbsar] Engine suffix not implemented on non-windows platforms")
  endif(NOT WIN32)
  message("[usd-fileformat/sbsar] Has USDSBSAR_ENGINE_DLL_SUFFIX ${USDSBSAR_ENGINE_DLL_SUFFIX}")
  set(CMAKE_CXX_FLAGS
      "${CMAKE_CXX_FLAGS} -DUSDSBSAR_ENGINE_DLL_SUFFIX=\"${USDSBSAR_ENGINE_DLL_SUFFIX}\""
  )
else(USDSBSAR_ENGINE_DLL_SUFFIX)
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -DUSDSBSAR_ENGINE_DLL_SUFFIX=\"\"")
endif(USDSBSAR_ENGINE_DLL_SUFFIX)
# ##############################################################################

# set compile flags
list(APPEND flags "${_PXR_CXX_FLAGS}")

usd_plugin_compile_config(usdSbsar)
if(WIN32)
  # Silence USD warnings
  list(APPEND flags "/wd4244" "/wd4305" "/wd4267")
  list(APPEND flags "-DNOMINMAX" "-DBOOST_ALL_DYN_LINK" "-DBOOST_ALL_NO_LIB")
  target_compile_definitions(${PLUGIN_NAME} PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX "DEBUG_TAG=SBSAR")
endif(WIN32)

if(USDSBSAR_ENABLE_FIX_STORM_16BIT)
  target_compile_definitions(${PLUGIN_NAME} PRIVATE FIX_STORM_16BIT)
endif()

# enable texture transform
if(USDSBSAR_ENABLE_TEXTURE_TRANSFORM)
  message("[usd-fileformat/sbsar] Building with Texture Transform Support")
  target_compile_definitions(${PLUGIN_NAME} PUBLIC USDSBSAR_ENABLE_TEXTURE_TRANSFORM)
else(USDSBSAR_ENABLE_TEXTURE_TRANSFORM)
  message("[usd-fileformat/sbsar] Building without Texture Transform Support")
endif(USDSBSAR_ENABLE_TEXTURE_TRANSFORM)

# tests linked libs
if(USDSBSAR_TEST_UNDEFINED_LIBS
   AND UNIX
   AND NOT APPLE)
  list(APPEND flags "-Wl,--no-allow-shlib-undefined" "-Wl,--no-undefined"
       "-pthread")
endif()

set(_boost_include_dir)
set(_pxr_include_dir)

# set selected flags
target_compile_options(${PLUGIN_NAME} PRIVATE ${flags})

# Guard for /Zc:inline
if(WIN32)
    if (MSVC_VERSION GREATER_EQUAL 1920)
        target_compile_options(${PLUGIN_NAME} PRIVATE "/Zc:inline-")
    endif()
endif() # WIN32

# ##############################################################################


# Allow an option for deferring the path replacement to install time
if(USD_PLUGIN_DEFER_LIBRARY_PATH_REPLACEMENT)
    # We still need to go through `configure_file` even with `USD_PLUGIN_DEFER_LIBRARY_PATH_REPLACEMENT` because we burn additional CMake variable beyond PLUG_INFO_LIBRARY_PATH
    # So we set `PLUG_INFO_LIBRARY_PATH` as a no op value and let other CMake variables being burnt in
    set(PLUG_INFO_LIBRARY_PATH "@PLUG_INFO_LIBRARY_PATH@")
else()
    set(PLUG_INFO_LIBRARY_PATH "../${CMAKE_SHARED_LIBRARY_PREFIX}${PLUGIN_NAME}${CMAKE_SHARED_LIBRARY_SUFFIX}")
endif()

configure_file(plugInfo.json.in plugInfo.json)
set_property(TARGET ${PLUGIN_NAME} APPEND PROPERTY RESOURCE "${CMAKE_CURRENT_BINARY_DIR}/plugInfo.json")
set_property(TARGET ${PLUGIN_NAME} APPEND PROPERTY RESOURCE_FILES "${CMAKE_CURRENT_BINARY_DIR}/plugInfo.json:plugInfo.json")

set_target_properties(${PLUGIN_NAME} PROPERTIES PUBLIC_HEADER "${PUBLIC_HEADERS}")
target_compile_definitions(${PLUGIN_NAME} PRIVATE USDSBSAR_EXPORTS)

set_property(TARGET ${PLUGIN_NAME} APPEND PROPERTY RESOURCE_FILES "generatedSchema.usda")
set_property(TARGET ${PLUGIN_NAME} APPEND PROPERTY RESOURCE_FILES "schema.usda")

# USDSBSAR_DESTINATION is set in the parent scope by the add_usd_fileformat macro

if(USDSBSAR_ENABLE_INSTALL)
  set_property(TARGET ${PLUGIN_NAME}
      APPEND PROPERTY
          INSTALL_RPATH "${plugin_install_rpath_root}/."
  )
  # Install the plugInfo.json file for the specific plugin
  install(
    TARGETS ${PLUGIN_NAME}
    EXPORT usd-fileformats-targets
    RUNTIME DESTINATION ${USDSBSAR_DESTINATION} COMPONENT Runtime
    LIBRARY DESTINATION ${USDSBSAR_DESTINATION} COMPONENT Runtime
    ARCHIVE DESTINATION ${USDSBSAR_DESTINATION} COMPONENT Runtime
    RESOURCE DESTINATION ${USDSBSAR_DESTINATION}/${PLUGIN_NAME}/resources COMPONENT Runtime
    PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR} COMPONENT Devel)

  if(USD_FILEFORMATS_ENABLE_INSTALL_PLUGINFO_ROOT)
    # Install the master plugInfo.json file for the install directory Note that this
    # one exists to make sure the plugin is easy to deploy in the plugin directory
    # of a pre-existing usd build which assumes the plugin has a
    # <pluginName>/resources/plugInfo.json
    install(
            FILES ${CMAKE_CURRENT_SOURCE_DIR}/plugInfo.root.json
            DESTINATION ${USDSBSAR_DESTINATION}
            RENAME plugInfo.json
            COMPONENT Runtime)
  endif()
endif()

if(USDSBSAR_ENABLE_INSTALL)
  install(
    FILES sbsarEngine/sbsarHostApi.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/sbsarEngine
    COMPONENT Devel)

endif()

# ##############################################################################
