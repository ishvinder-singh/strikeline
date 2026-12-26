# Writes the bytes of FILE to HEADER, as an array called NAME.
file(READ ${FILE} bytes HEX)
string(LENGTH "${bytes}" length)
math(EXPR size "${length} / 2")
string(REGEX REPLACE "(..)" "0x\\1," bytes "${bytes}")
file(WRITE ${HEADER} "// Generated.\n#include <array>\n"
  "alignas(8) inline constexpr std::array<unsigned char, ${size}> ${NAME} = {${bytes}};\n")
