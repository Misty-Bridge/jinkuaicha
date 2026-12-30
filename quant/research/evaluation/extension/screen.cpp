// Apply ML10's deterministic screen only to the supplied pre-validation rows.
#include "index.hpp"
#include <iostream>
#include <sstream>
#include <set>

int main(int argc, char** argv) try {
    if (argc != 2) return 2;
    auto cap = std::stoul(argv[1]);
    idx::Panel panel;
    idx::Groups groups;
    std::string line;
    std::size_t n = 0;
    while (std::getline(std::cin, line)) {
        std::istringstream ss(line);
        std::string id, group, value;
        if (!(ss >> id >> group) || groups.contains(id)) return 3;
        groups[id] = group;
        while (ss >> value) panel[id].push_back(std::stod(value));
        if (n && n != panel[id].size()) return 4;
        n = panel[id].size();
    }
    auto picked = idx::select(panel, groups, 0, n, cap);
    std::cout << "id,group,cluster,duplicate,keep\n";
    for (const auto& [id, family] : groups) {
        std::cout << id << ',' << family << ',';
        auto it = picked.find(id);
        if (it == picked.end()) {
            std::cout << ",,0\n";
        } else {
            const auto& item = it->second;
            std::cout << item.cluster << ',' << item.duplicate << ',' << item.keep << '\n';
        }
    }
    return !std::cout.good();
} catch (const std::exception& e) {
    std::cerr << "Screen rejected: " << e.what() << '\n';
    return 1;
}
