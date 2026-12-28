include_guard(GLOBAL)

# Adds a generated source file holding `input` as the array `symbol` to a target.
function(beleth_embed target input symbol)
  set(output "${CMAKE_CURRENT_BINARY_DIR}/embedded/${symbol}.cpp")
  add_custom_command(
    OUTPUT "${output}"
    COMMAND "${CMAKE_COMMAND}" "-DINPUT=${input}" "-DOUTPUT=${output}" "-DSYMBOL=${symbol}" -P "${PROJECT_SOURCE_DIR}/cmake/EmbedFile.cmake"
    DEPENDS "${input}" "${PROJECT_SOURCE_DIR}/cmake/EmbedFile.cmake"
    COMMENT "Embedding ${symbol}"
    VERBATIM)
  target_sources(${target} PRIVATE "${output}")
endfunction()

# beleth_add_plugin(<folder> NAME "Beleth Thing" AU_CODE Thng [INSTRUMENT | NOTE_EFFECT | NOTES_IN])
#
# Builds plugins/<folder>/<folder>.cpp, which must define `const PluginInfo& bsp::<folder>::info()`, in every format.
# AU_CODE is four characters, unique in this project, and must never change once released.
function(beleth_add_plugin folder)
  cmake_parse_arguments(ARG "INSTRUMENT;NOTE_EFFECT;NOTES_IN" "NAME;AU_CODE" "" ${ARGN})
  set(library beleth-${folder})
  add_library(${library} STATIC "${PROJECT_SOURCE_DIR}/plugins/${folder}/${folder}.cpp")
  target_link_libraries(${library} PUBLIC beleth-core PRIVATE beleth-warnings)
  set_property(GLOBAL APPEND PROPERTY BELETH_PLUGINS ${folder})

  if(NOT BELETH_BUILD_PLUGINS)
    return()
  endif()

  set(BELETH_NAMESPACE ${folder})
  set(entry "${CMAKE_CURRENT_BINARY_DIR}/entries/${folder}.cpp")
  configure_file("${PROJECT_SOURCE_DIR}/cmake/entry.cpp.in" "${entry}" @ONLY)

  string(REPLACE "_" "-" id "${folder}")  # Bundle identifiers allow no underscores.
  set(formats CLAP VST3)
  if(APPLE)
    list(APPEND formats AUV2)
  endif()
  set(au_type aufx)
  if(ARG_INSTRUMENT)
    set(au_type aumu)
  elseif(ARG_NOTE_EFFECT)
    set(au_type aumi)
  elseif(ARG_NOTES_IN)
    set(au_type aumf)
  endif()
  make_clapfirst_plugins(
    TARGET_NAME ${library}
    IMPL_TARGET ${library}
    OUTPUT_NAME "${ARG_NAME}"
    ENTRY_SOURCE "${entry}"
    BUNDLE_IDENTIFIER "beleth.simpleplugins.${id}"
    BUNDLE_VERSION "${PROJECT_VERSION}"
    COPY_AFTER_BUILD FALSE
    PLUGIN_FORMATS ${formats}
    ASSET_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/plugins"
    AUV2_MANUFACTURER_NAME "Beleth"
    AUV2_MANUFACTURER_CODE "Blth"
    AUV2_SUBTYPE_CODE "${ARG_AU_CODE}"
    AUV2_INSTRUMENT_TYPE "${au_type}")

  if(APPLE)
    # clap-wrapper copies the Audio Unit's Info.plist in when it links, and CMake writes its own over it at every
    # configure. Giving CMake the final file makes both the same, so configuring again does not break the bundle.
    math(EXPR au_version "${PROJECT_VERSION_MAJOR} * 65536 + ${PROJECT_VERSION_MINOR} * 256 + ${PROJECT_VERSION_PATCH}")
    set(plist "${CMAKE_CURRENT_BINARY_DIR}/entries/${folder}.plist")
    configure_file("${PROJECT_SOURCE_DIR}/cmake/AudioUnitInfo.plist.in" "${plist}" @ONLY)
    set_target_properties(${library}_auv2 PROPERTIES MACOSX_BUNDLE_INFO_PLIST "${plist}")
    set_property(TARGET ${library}_auv2 APPEND PROPERTY LINK_DEPENDS "${plist}")
    add_custom_command(TARGET ${library}_auv2 POST_BUILD
      COMMAND "${CMAKE_COMMAND}" -E copy "${plist}" "$<TARGET_BUNDLE_CONTENT_DIR:${library}_auv2>/Info.plist"
      VERBATIM)

    # The linker only signs the executable. Sign the finished bundle, with an ad hoc identity unless one is given.
    foreach(format clap vst3 auv2)
      add_custom_command(TARGET ${library}_${format} POST_BUILD
        COMMAND codesign --force --sign "${BELETH_CODESIGN_IDENTITY}" "$<TARGET_BUNDLE_DIR:${library}_${format}>"
        VERBATIM)
    endforeach()
  endif()
endfunction()
