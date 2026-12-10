#include "preen/version.hpp"

#include <cctype>
#include <iostream>
#include <string>
#include <string_view>

namespace {

bool valid_version(std::string_view value) {
    bool digit = false;
    for (const char character : value) {
        if (std::isdigit(static_cast<unsigned char>(character))) {
            digit = true;
            continue;
        }
        if (character != '.' && character != '-' && character != '+') {
            return false;
        }
    }
    return digit;
}

}  // namespace

int main() {
    if (!valid_version(preen::version)) {
        std::cerr << "unexpected version: " << preen::version << '\n';
        return 1;
    }
    if (preen::version_line() != "preen " + std::string(preen::version)) {
        std::cerr << "unexpected version line: " << preen::version_line() << '\n';
        return 1;
    }
    return 0;
}
