#include "preen/scan.hpp"
#include "preen/i18n.hpp"

#include <algorithm>
#include <iostream>
#include <string_view>

namespace {

void print_name(std::ostream& output, std::string_view name) {
    constexpr std::string_view hex = "0123456789abcdef";
    output << '"';
    for (const unsigned char byte : name) {
        if (byte < 0x20 || byte == 0x7f) {
            output << "\\x" << hex[byte >> 4] << hex[byte & 0xf];
        } else {
            if (byte == '\\' || byte == '"') {
                output << '\\';
            }
            output << static_cast<char>(byte);
        }
    }
    output << '"';
}

}  // namespace

int main(int argc, char** argv) try {
    using preen::tr;
    if (argc != 2) {
        std::cerr << tr("cli.usage") << '\n';
        return 2;
    }

    auto result = preen::scan_directory(argv[1]);
    std::stable_sort(result.entries.begin(), result.entries.end(), [](const auto& left, const auto& right) {
        return left.allocated_bytes > right.allocated_bytes;
    });

    std::cout << tr("cli.columns") << '\n';
    for (const auto& entry : result.entries) {
        std::cout << entry.allocated_bytes << '\t';
        print_name(std::cout, entry.name.native());
        std::cout << '\n';
    }
    std::cout << result.allocated_bytes << '\t' << tr("cli.total") << '\n';
    for (const auto& issue : result.issues) {
        std::cerr << tr("cli.read_failed");
        print_name(std::cerr, issue.path.native());
        std::cerr << " (" << issue.error.message() << ")\n";
    }
    return result.issues.empty() ? 0 : 1;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
