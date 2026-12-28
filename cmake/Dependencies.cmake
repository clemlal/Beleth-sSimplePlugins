# Everything is pinned. Point FETCHCONTENT_SOURCE_DIR_<NAME> at a local copy to build offline.
include(FetchContent)

if(BELETH_BUILD_PLUGINS)
  # Turns our CLAP plugins into VST3 and Audio Units, and fetches the CLAP, VST3 (3.8, MIT) and AudioUnit SDKs.
  set(CLAP_WRAPPER_DOWNLOAD_DEPENDENCIES ON CACHE BOOL "" FORCE)
  FetchContent_Declare(clap-wrapper
    GIT_REPOSITORY https://github.com/free-audio/clap-wrapper.git
    GIT_TAG c3a2531a5e66572b4246fc64271e2103d0de37bb # v0.18.0
    PATCH_COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_LIST_DIR}/PatchClapWrapper.cmake"
    EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(clap-wrapper)
else()
  FetchContent_Declare(clap
    GIT_REPOSITORY https://github.com/free-audio/clap.git
    GIT_TAG 1.2.10
    GIT_SHALLOW ON
    EXCLUDE_FROM_ALL)
  FetchContent_MakeAvailable(clap)
endif()
