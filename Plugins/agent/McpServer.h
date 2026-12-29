#pragma once

#include <nlohmann/json.hpp>

#include <functional>
#include <memory>
#include <string>

// Model Context Protocol server over Streamable HTTP, for this computer only (127.0.0.1).
// Requests arrive on background threads; tool calls are queued and run by pump() on the main thread.
class McpServer {
public:
    using json    = nlohmann::ordered_json;
    using Respond = std::function<void(const json& toolResult)>;  // may be called later, from the main thread
    // For tools that take long: how much is done, from 0 to 1, and what is being done. From the main thread, until the response. Clients that
    // want to know get it as notifications; for all, it shows that the call is still alive.
    using Progress = std::function<void(float done, const std::string& text)>;
    using Handler  = std::function<void(const std::string& tool, const json& args, const Respond& respond, const Progress& progress)>;

    // `wake` is called from background threads when a tool call is waiting for pump().
    McpServer(json tools, std::string instructions, std::function<void()> wake = {});
    ~McpServer();

    bool start(int port, std::string& error);  // port 0 picks a free one
    void stop();                               // tool calls still waiting are answered with an error
    bool running() const;
    int  port() const;

    void        pump(const Handler& handler);
    std::string clientName() const;  // of the last client that connected, or ""

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
