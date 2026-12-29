#pragma once

#include <optional>
#include <string>
#include <vector>

// Another program, without a window, that ends with this object if it still runs then.
class Process {
public:
    Process(const std::string& program, const std::vector<std::string>& arguments);  // throws if it cannot be started
    ~Process();

    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    std::optional<int> exitCode() const;  // nothing while it runs

private:
    void* handle_ = nullptr;
};

std::string ownProgram();  // the file of this program
