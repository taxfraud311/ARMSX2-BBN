# PSBBN frontend for PS2 Mode: the PSBBN UI engine (engine/, synced from psbbn-android by
# tools/sync-psbbn-engine.sh) and its JNI bridge. Its own library: it shares nothing with the core.
file(GLOB PSBBN_ENGINE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/engine/*.cpp)
add_library(psbbn SHARED ${PSBBN_ENGINE_SOURCES} psbbn_jni.cpp)
target_include_directories(psbbn PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/engine)
target_compile_features(psbbn PRIVATE cxx_std_17)
target_compile_options(psbbn PRIVATE -O2 -fvisibility=hidden -Wno-unused-function)
target_link_libraries(psbbn PRIVATE GLESv3 log android)
