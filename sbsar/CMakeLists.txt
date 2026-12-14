# Dependencies options
option(substance_DIR
       "Directory for external substance engine location" "")

cmake_dependent_option(USDSBSAR_ENABLE_INSTALL "Enable installation of plugin artifacts" ON "USD_FILEFORMATS_ENABLE_INSTALL" OFF)
# Substance Engine options
option(USDSBSAR_ENABLE_VULKAN "Enable Vulkan as backend for Substance Engine" OFF)

# Plugin features options
option(USDSBSAR_ENABLE_TEXTURE_TRANSFORM "Enables properties for tiling/scaling/rotating textures" ON)
option(USDSBSAR_ENABLE_FIX_STORM_16BIT "Enables fix storm 16bit textures issues" ON)
# Tests options (avaible only on windows)
option(USDSBSAR_TEST_UNDEFINED_LIBS "Raise error if at the end of compilation libs are not correctly linked" ON)
# Cache settings
# Asset cache: Stores rendered texture data. Increase for high-resolution workflows.
# Recommended: 1GB for HD, 2GB for 2K/4K, 4GB+ for 8K
set(USDSBSAR_CACHE_SIZE 2000000000 CACHE "" STRING)  # 2GB for high-res rendering support
set(USDSBSAR_IMAGE_CACHE_SIZE 1000000000 CACHE "" STRING)
set(USDSBSAR_PACKAGE_LIMIT 10 CACHE "" STRING)

# Check if we're on an Apple silicon platform
set(USDSBSAR_BUILD_APPLE_SILICON OFF)
# This is the official flag from the cmake documentation
if(CMAKE_APPLE_SILICON_PROCESSOR)
  if(CMAKE_APPLE_SILICON_PROCESSOR STREQUAL "arm64")
    set(USDSBSAR_BUILD_APPLE_SILICON ON)
  endif()
elseif(CMAKE_HOST_SYSTEM_PROCESSOR STREQUAL "arm64")
  # If the official flag isn't set (which seems to be the case by default) we just check the host processor type
  set(USDSBSAR_BUILD_APPLE_SILICON ON)
endif()

if(WIN32)
  # List d3d11 before ogl3 to give preference to the D3D11 engine
  set(USDSBSAR_DEFAULT_SUBSTANCE_ENGINES d3d11_blend ogl3_blend sse2_blend)
elseif(USDSBSAR_BUILD_APPLE_SILICON)
  # cmake/substance_engine.cmake installs cpu_blend instead of neon_blend when
  # the resolved substance SDK package is a universal build that doesn't ship
  # a neon_blend variant. List it last so it's only used as a fallback.
  set(USDSBSAR_DEFAULT_SUBSTANCE_ENGINES mtl_blend ogl3_blend neon_blend cpu_blend)
else()
  # Linux and Intel Mac
  # cmake/substance_engine.cmake installs cpu_blend instead of sse2_blend when
  # the resolved substance SDK package is a universal build that doesn't ship
  # an sse2_blend variant. List it last so it's only used as a fallback.
  set(USDSBSAR_DEFAULT_SUBSTANCE_ENGINES mtl_blend ogl3_blend sse2_blend cpu_blend)
endif()

if(USDSBSAR_ENABLE_VULKAN)
  # Appending the Vulkan engine for now. Usually we pick the first available engine
  list(APPEND USDSBSAR_DEFAULT_SUBSTANCE_ENGINES vk_blend)
endif()

set(USDSBSAR_SUBSTANCE_ENGINES "${USDSBSAR_DEFAULT_SUBSTANCE_ENGINES}" CACHE
      STRING "List of Substance Engine implementations")

if (NOT TARGET usd)
    find_package(pxr REQUIRED)
endif()

# Install path options
set(USDSBSAR_RUNTIME_INSTALL_PATH
    ""
    CACHE STRING
          "Install directory for engines and other dependent shared library")
set(USDSBSAR_RPATH
    ""
    CACHE STRING
          "linux/mac only research path for dependencies")
# ##############################################################################

# build type as upper case, usefull to set IMPORT_LOCATION_DEBUG/RELEASE
string(TOUPPER "${CMAKE_BUILD_TYPE}" UPPER_BUILD_TYPE)

# prepare for include project's cmake finds and macros and pxrConfig's directory
list(APPEND CMAKE_MODULE_PATH ${PROJECT_SOURCE_DIR}/sbsar/cmake)

# if not set, set default runtime directory and rpath
if(NOT USDSBSAR_RUNTIME_INSTALL_PATH)
  if(WIN32)
    set(USDSBSAR_RUNTIME_INSTALL_PATH "bin")
  else()
    set(USDSBSAR_RUNTIME_INSTALL_PATH "lib")
  endif(WIN32)
endif(NOT USDSBSAR_RUNTIME_INSTALL_PATH)
if(NOT USDSBSAR_RPATH)
  set(USDSBSAR_RPATH "${USDSBSAR_RUNTIME_INSTALL_PATH}")
endif()

# find dependent packages

find_package(ZLIB REQUIRED)

include(substance_engine)

add_subdirectory(src)

# Pass this list from the src/CMakeLists.txt to the parent scope
set(SBSAR_EXT_LIST ${SBSAR_EXT_LIST} PARENT_SCOPE)

if(USD_FILEFORMATS_BUILD_TESTS)
  add_subdirectory(test)
endif()

fileformats_register_plugin("usdSbsar")
