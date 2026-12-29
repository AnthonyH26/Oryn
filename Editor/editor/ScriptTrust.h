#pragma once

#include <string>
#include <vector>

// The folders whose scripts the user has allowed to run. Those that come with the engine always may.
namespace scriptTrust {

std::vector<std::string> read();  // throws if the list is damaged
bool                     write(const std::vector<std::string>& folders);
bool                     allows(const std::vector<std::string>& folders, const std::string& path);
bool                     within(const std::string& path, const std::string& folder);

}  // namespace scriptTrust
