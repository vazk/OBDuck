#include "obduck/vectors/vector_file.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

#ifndef OBDUCK_TESTVECTORS_DIR
#error "OBDUCK_TESTVECTORS_DIR must be defined by lib_firmware/components/vectors/CMakeLists.txt"
#endif

namespace obduck {
namespace vectors {

const char* testvectors_directory() {
    return OBDUCK_TESTVECTORS_DIR;
}

JsonValue load_vector(const std::string& file_name) {
    const std::string path = std::string(OBDUCK_TESTVECTORS_DIR) + "/" + file_name;

    std::ifstream file(path.c_str(), std::ios::binary);
    if (!file.is_open()) {
        std::fprintf(stderr,
                     "obduck::vectors: cannot open committed test vector %s\n"
                     "  docs/14-wire-format.md makes this file part of the specification;\n"
                     "  a test that cannot read it has proved nothing.\n",
                     path.c_str());
        std::abort();
    }

    std::ostringstream buffer;
    buffer << file.rdbuf();
    const std::string text = buffer.str();

    JsonValue document;
    std::string error;
    if (!parse_json(text, document, error)) {
        std::fprintf(stderr, "obduck::vectors: %s is not valid JSON: %s\n", path.c_str(),
                     error.c_str());
        std::abort();
    }
    return document;
}

}  // namespace vectors
}  // namespace obduck
