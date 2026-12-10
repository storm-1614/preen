#include "preen/version.hpp"

#include <iostream>
#include <regex>
#include <string>

int main() {
    const std::regex version_pattern(R"([0-9]+\.[0-9]+\.[0-9]+([+-][0-9A-Za-z.-]+)?)");
    if (!std::regex_match(preen::version.begin(), preen::version.end(), version_pattern)) {
        std::cerr << "unexpected version: " << preen::version << '\n';
        return 1;
    }
    if (preen::version_line() != "preen " + std::string(preen::version)) {
        std::cerr << "unexpected version line: " << preen::version_line() << '\n';
        return 1;
    }
    return 0;
}
