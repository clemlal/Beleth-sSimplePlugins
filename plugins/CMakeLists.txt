beleth_add_plugin(trim NAME "Beleth Trim" AU_CODE Trim)
beleth_add_plugin(gate NAME "Beleth Gate" AU_CODE Gate)
beleth_add_plugin(echo NAME "Beleth Echo" AU_CODE Echo)
beleth_add_plugin(compressor NAME "Beleth Compressor" AU_CODE Comp)
beleth_add_plugin(limiter NAME "Beleth Limiter" AU_CODE Limt)
beleth_add_plugin(eq NAME "Beleth EQ" AU_CODE Equa)
beleth_add_plugin(reverb NAME "Beleth Reverb" AU_CODE Rvrb)
beleth_add_plugin(multiband NAME "Beleth Multiband" AU_CODE Mbnd)
beleth_add_plugin(synth NAME "Beleth Synth" AU_CODE Synt INSTRUMENT)
beleth_add_plugin(convolver NAME "Beleth Convolver" AU_CODE Conv)

# The convolver carries its impulse responses inside the binary, so there is nothing to install or lose.
set(ir_folder "${PROJECT_SOURCE_DIR}/resources/ir")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ir_folder}/index.txt")
file(STRINGS "${ir_folder}/index.txt" ir_lines REGEX "^[^#].*[|]")
set(ir_declarations "")
set(ir_entries "")
foreach(line IN LISTS ir_lines)
  string(REPLACE "|" ";" fields "${line}")
  list(GET fields 0 ir_file)
  list(GET fields 1 ir_name)
  string(MAKE_C_IDENTIFIER "beleth_ir_${ir_file}" symbol)
  beleth_embed(beleth-convolver "${ir_folder}/${ir_file}" ${symbol})
  file(SIZE "${ir_folder}/${ir_file}" ir_size)
  string(APPEND ir_declarations "extern const unsigned long long ${symbol}[];\n")
  string(APPEND ir_entries "    {\"${ir_name}\", reinterpret_cast<const unsigned char*>(${symbol}), ${ir_size}},\n")
endforeach()
list(LENGTH ir_lines ir_count)
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/impulse_list.cpp" @ONLY CONTENT
"// Generated from resources/ir/index.txt
#include \"impulses.hpp\"

@ir_declarations@
namespace bsp::convolver {
const BuiltInImpulse kBuiltInImpulses[] = {
@ir_entries@};
const size_t kBuiltInImpulseCount = @ir_count@;
}  // namespace bsp::convolver
")
target_sources(beleth-convolver PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/impulse_list.cpp")
target_include_directories(beleth-convolver PRIVATE convolver)
