include(GoogleTest)

add_executable(gltfSanityTests sanityTests.cpp)

usd_plugin_compile_config(gltfSanityTests)

target_link_libraries(gltfSanityTests
PRIVATE
    usd
    usdLux
    usdShade
    GTest::gtest
    GTest::gtest_main
    fileformatUtilsTest
    gtestCommon
    nlohmann_json::nlohmann_json
)

gtest_add_tests(TARGET gltfSanityTests AUTO)

# The Draco regression test (ImportDracoMeshHasGeometry) needs a *functional* KHR_draco_mesh_compression
# decoder, which requires more than USD_FILEFORMATS_ENABLE_DRACO=ON: usdGltf only compiles the decoder
# when tinygltf is header-only (a static tinygltf carries no draco symbols, so the mesh imports empty).
# gltf/src publishes the real capability as the USDGLTF_DRACO_DECODE_AVAILABLE global property; gate the
# test and its asset on it (also passed to the test as a compile define of the same name) so builds
# without a working decoder don't run a test they cannot satisfy.
get_property(_usdgltf_draco_decode_available GLOBAL PROPERTY USDGLTF_DRACO_DECODE_AVAILABLE)
if(_usdgltf_draco_decode_available)
    target_compile_definitions(gltfSanityTests PRIVATE USDGLTF_DRACO_DECODE_AVAILABLE)
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/DracoCompressedMesh.glb" "${CMAKE_CURRENT_BINARY_DIR}/DracoCompressedMesh.glb" COPYONLY)
endif()
unset(_usdgltf_draco_decode_available)

configure_file("${CMAKE_CURRENT_SOURCE_DIR}/SanityCube.gltf" "${CMAKE_CURRENT_BINARY_DIR}/SanityCube.gltf" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/Cube.bin" "${CMAKE_CURRENT_BINARY_DIR}/Cube.bin" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/Cube_BaseColor.png" "${CMAKE_CURRENT_BINARY_DIR}/Cube_BaseColor.png" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/Cube_MetallicRoughness.png" "${CMAKE_CURRENT_BINARY_DIR}/Cube_MetallicRoughness.png" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/TextureFallback.usda" "${CMAKE_CURRENT_BINARY_DIR}/TextureFallback.usda" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/TransmissionThinWalled.gltf" "${CMAKE_CURRENT_BINARY_DIR}/TransmissionThinWalled.gltf" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/TransmissionVolumetric.gltf" "${CMAKE_CURRENT_BINARY_DIR}/TransmissionVolumetric.gltf" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/ExtCoat.gltf" "${CMAKE_CURRENT_BINARY_DIR}/ExtCoat.gltf" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/ExtDiffuseRoughness.gltf" "${CMAKE_CURRENT_BINARY_DIR}/ExtDiffuseRoughness.gltf" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/ExtDispersion.gltf" "${CMAKE_CURRENT_BINARY_DIR}/ExtDispersion.gltf" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/ExtFuzz.gltf" "${CMAKE_CURRENT_BINARY_DIR}/ExtFuzz.gltf" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/ExtIridescence.gltf" "${CMAKE_CURRENT_BINARY_DIR}/ExtIridescence.gltf" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/ExtCoatSimple.gltf" "${CMAKE_CURRENT_BINARY_DIR}/ExtCoatSimple.gltf" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/ExtVolumeScatterTransmission.gltf" "${CMAKE_CURRENT_BINARY_DIR}/ExtVolumeScatterTransmission.gltf" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/ExtVolumeScatterDiffuseTransmission.gltf" "${CMAKE_CURRENT_BINARY_DIR}/ExtVolumeScatterDiffuseTransmission.gltf" COPYONLY)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/openpbr_base_weight.usda" "${CMAKE_CURRENT_BINARY_DIR}/openpbr_base_weight.usda" COPYONLY)
