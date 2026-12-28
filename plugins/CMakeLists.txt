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
beleth_add_plugin(notes NAME "Beleth Notes" AU_CODE Note NOTE_EFFECT)
beleth_add_plugin(velocity NAME "Beleth Velocity" AU_CODE Velo NOTE_EFFECT)
beleth_add_plugin(chord NAME "Beleth Chord" AU_CODE Chrd NOTE_EFFECT)
beleth_add_plugin(arp NAME "Beleth Arp" AU_CODE Arpg NOTE_EFFECT)
beleth_add_plugin(note_echo NAME "Beleth Note Echo" AU_CODE Nech NOTE_EFFECT)
beleth_add_plugin(steps NAME "Beleth Steps" AU_CODE Step NOTE_EFFECT)
beleth_add_plugin(control NAME "Beleth Control" AU_CODE Ctrl NOTE_EFFECT)
beleth_add_plugin(monitor NAME "Beleth Monitor" AU_CODE Moni NOTE_EFFECT)
beleth_add_plugin(chorus NAME "Beleth Chorus" AU_CODE Chor)
beleth_add_plugin(phaser NAME "Beleth Phaser" AU_CODE Phas)
beleth_add_plugin(tremolo NAME "Beleth Tremolo" AU_CODE Trem)
beleth_add_plugin(saturator NAME "Beleth Saturator" AU_CODE Satu)
beleth_add_plugin(transient NAME "Beleth Transient" AU_CODE Tran)
beleth_add_plugin(tone NAME "Beleth Tone" AU_CODE Tone)
beleth_add_plugin(meter NAME "Beleth Meter" AU_CODE Metr)
beleth_add_plugin(pitch NAME "Beleth Pitch" AU_CODE Ptch)
beleth_add_plugin(spectral NAME "Beleth Spectral" AU_CODE Spec)
beleth_add_plugin(tune NAME "Beleth Tune" AU_CODE Tune)
beleth_add_plugin(vocoder NAME "Beleth Vocoder" AU_CODE Voco NOTES_IN)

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
