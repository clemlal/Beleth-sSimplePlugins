# Turns a file into a C++ array: cmake -DINPUT=... -DOUTPUT=... -DSYMBOL=... -P EmbedFile.cmake
# 64-bit words compile much faster than single bytes. Every supported platform is little-endian.
file(SIZE "${INPUT}" size)
file(READ "${INPUT}" hex HEX)
math(EXPR padding "(8 - ${size} % 8) % 8")
string(REPEAT "00" ${padding} zeros)
string(REGEX REPLACE "(..)(..)(..)(..)(..)(..)(..)(..)" "0x\\8\\7\\6\\5\\4\\3\\2\\1ULL,\n" words "${hex}${zeros}")
file(WRITE "${OUTPUT}"
     "#include <cstddef>\nextern const unsigned long long ${SYMBOL}[];\nextern const size_t ${SYMBOL}_size;\n"
     "const unsigned long long ${SYMBOL}[] = {\n${words}};\nconst size_t ${SYMBOL}_size = ${size};\n")
