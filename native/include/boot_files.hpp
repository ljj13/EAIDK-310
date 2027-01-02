#pragma once
#include "io.hpp"
#include "runtime.hpp"
namespace eaidk::storage {
struct Menu {
    std::string selected;
    std::vector<std::pair<std::string,Settings>> entries;
};
Menu parse_menu(std::string_view text);
bool kernel_id(std::string_view name);
nlohmann::json offline(const Path &root);
nlohmann::json inventory(const Path &boot,const Path &modules);
nlohmann::json live_inventory(const Path &boot,const Path &modules,const nlohmann::json &state,
                              const std::string &running);
Path checked(const Path &root,std::string_view name);
bool trusted_install_node(const Path &path,bool directory);
size_t audit_modules(const Path &tree);
}
