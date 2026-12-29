#include "agent/McpServer.h"

#include <httplib.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>

using json = McpServer::json;

namespace {

// Newest first. The first one is offered to clients that ask for a version we don't know.
constexpr std::array<const char*, 3> kProtocolVersions = {"2025-06-18", "2025-03-26", "2024-11-05"};

constexpr auto kQueueTimeout = std::chrono::seconds(15);  // e.g. while a file dialog blocks the editor
constexpr auto kRunTimeout   = std::chrono::seconds(60);

struct PendingCall {
    std::string tool;
    json        args;

    std::mutex              mutex;
    std::condition_variable changed;
    bool                    started = false, cancelled = false;
    std::optional<json>     result;

    json                                  token;           // of the client, if it wants to hear about the progress
    std::optional<json>                   progress;        // the latest news that it has not got yet
    float                                 told = -1.0f;    // has to grow each time
    std::chrono::steady_clock::time_point alive = std::chrono::steady_clock::now();
};

json rpcResult(const json& id, json result) { return {{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}}; }
json rpcError(const json& id, int code, const std::string& message) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}
json toolError(const std::string& message) {
    return {{"content", json::array({{{"type", "text"}, {"text", "Error: " + message}}})}, {"isError", true}};
}

// httplib's Server::stop() closes the listening socket, which is only safe on the thread that is using it:
// from any other, that thread may go on to use a handle that is closed or already belongs to something else.
// So the accept thread is asked to stop, and does it itself, here or in the accept handler.
class Workers : public httplib::TaskQueue {
public:
    explicit Workers(std::function<void()> idle) : idle_(std::move(idle)) {}
    bool enqueue(std::function<void()> task) override { return pool_.enqueue(std::move(task)); }
    void shutdown() override { pool_.shutdown(); }
    void on_idle() override { idle_(); }

private:
    httplib::ThreadPool   pool_{8};  // a call that takes long keeps one busy
    std::function<void()> idle_;
};

}  // namespace

struct McpServer::Impl {
    json                  tools;
    std::string           instructions;
    std::function<void()> wake;

    std::unique_ptr<httplib::Server> http;
    std::thread                      listener;
    int                              port = 0;
    std::atomic<bool>                stopping{false};

    mutable std::mutex                       mutex;  // guards the two below
    std::deque<std::shared_ptr<PendingCall>> queue;
    std::string                              client;

    std::shared_ptr<PendingCall> submit(const std::string& name, json args, json token) {
        auto call   = std::make_shared<PendingCall>();
        call->tool  = name;
        call->args  = std::move(args);
        call->token = std::move(token);
        {
            std::lock_guard lock(mutex);
            queue.push_back(call);
        }
        if (wake) wake();
        return call;
    }

    // Blocks a background thread until the main thread has run the tool, or, if `news`, until there is some progress: then without a result.
    std::optional<json> await(const std::shared_ptr<PendingCall>& call, bool news) {
        std::unique_lock lock(call->mutex);
        while (!call->result) {
            if (news && call->progress) return std::nullopt;
            call->changed.wait_for(lock, std::chrono::milliseconds(50));
            if (call->result) break;
            const auto waited = std::chrono::steady_clock::now() - call->alive;
            if (stopping) {
                call->cancelled = true;
                return toolError("the user turned the MCP server off");
            }
            if (!call->started && waited > kQueueTimeout) {
                call->cancelled = true;
                return toolError("the editor is busy (perhaps a dialog is open); the call was not carried out");
            }
            if (waited > kRunTimeout) return toolError("the call took too long; check the current state with get_scene");
        }
        return *call->result;
    }

    // Returns the response, or nothing for a notification, and for a call whose progress is to be reported until it ends: `slow`.
    std::optional<json> handle(const json& message, bool streams, std::shared_ptr<PendingCall>& slow) {
        const json id = message.is_object() ? message.value("id", json()) : json();
        if (!message.is_object() || message.value("jsonrpc", json()) != "2.0") return rpcError(id, -32600, "Invalid request");
        const json method = message.value("method", json());
        if (!method.is_string()) {
            if (message.contains("result") || message.contains("error")) return {};  // a response; we never ask anything
            return rpcError(id, -32600, "Invalid request");
        }
        if (!message.contains("id")) return {};
        if (!id.is_string() && !id.is_number()) return rpcError(json(), -32600, "Invalid request id");
        const json params = message.value("params", json::object());
        if (!params.is_object()) return rpcError(id, -32602, "\"params\" must be an object");

        if (method == "initialize") {
            const json info = params.value("clientInfo", json::object());
            if (info.is_object()) {
                const json name = info.value("title", info.value("name", json()));
                std::lock_guard lock(mutex);
                client = name.is_string() ? name.get<std::string>().substr(0, 60) : "Agent";
            }
            const json  requested = params.value("protocolVersion", json());
            const char* version   = kProtocolVersions[0];
            for (const char* v : kProtocolVersions) if (requested == v) version = v;
            return rpcResult(id, {{"protocolVersion", version},
                                  {"capabilities", {{"tools", json::object()}}},
                                  {"serverInfo", {{"name", "oryn"}, {"title", "Oryn"}, {"version", "1.0.0"}}},
                                  {"instructions", instructions}});
        }
        if (method == "ping") return rpcResult(id, json::object());
        if (method == "tools/list") return rpcResult(id, {{"tools", tools}});
        if (method == "tools/call") {
            const json name = params.value("name", json());
            const json args = params.value("arguments", json::object());
            if (!name.is_string()) return rpcError(id, -32602, "\"name\" is missing");
            if (std::none_of(tools.begin(), tools.end(), [&](const json& t) { return t["name"] == name; })) {
                return rpcError(id, -32602, "Unknown tool: " + name.get<std::string>());
            }
            if (!args.is_object()) return rpcError(id, -32602, "\"arguments\" must be an object");
            const json meta  = params.value("_meta", json::object());
            json       token = streams && meta.is_object() ? meta.value("progressToken", json()) : json();
            if (!token.is_string() && !token.is_number_integer()) token = nullptr;
            const bool news = !token.is_null();
            const auto call = submit(name.get<std::string>(), args, std::move(token));
            if (auto result = await(call, news)) return rpcResult(id, std::move(*result));
            slow = call;
            return {};
        }
        return rpcError(id, -32601, "Method not found: " + method.get<std::string>());
    }

    // Web pages can send requests to localhost too. Refusing foreign Host and Origin headers keeps them out
    // (including DNS rebinding), as the MCP specification requires.
    bool isLocal(const httplib::Request& request) const {
        const std::string suffix = ":" + std::to_string(port);
        const std::string host   = request.get_header_value("Host");
        if (host != "127.0.0.1" + suffix && host != "localhost" + suffix) return false;
        const std::string origin = request.get_header_value("Origin");
        return origin.empty() || origin == "http://127.0.0.1" + suffix || origin == "http://localhost" + suffix;
    }

    void post(const httplib::Request& request, httplib::Response& response) {
        auto send = [&](int status, const json& body) {
            response.status = status;
            response.set_content(body.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");
        };
        if (request.get_header_value("Content-Type").rfind("application/json", 0) != 0) {
            return send(415, rpcError(json(), -32600, "Content-Type must be application/json"));
        }
        const json message = json::parse(request.body, nullptr, false);
        if (message.is_discarded()) return send(400, rpcError(json(), -32700, "Parse error"));
        try {
            std::shared_ptr<PendingCall> slow;
            const bool streams = request.get_header_value("Accept").find("text/event-stream") != std::string::npos;
            const auto reply   = handle(message, streams, slow);
            if (slow) {
                response.set_chunked_content_provider("text/event-stream", [this, slow, id = message["id"]](size_t, httplib::DataSink& sink) {
                    const auto write = [&](const json& j) {
                        const std::string text = "event: message\ndata: " + j.dump(-1, ' ', false, json::error_handler_t::replace) + "\n\n";
                        return sink.write(text.data(), text.size());
                    };
                    if (auto result = await(slow, true)) {
                        write(rpcResult(id, std::move(*result)));
                        sink.done();
                        return true;
                    }
                    json news;
                    {
                        std::lock_guard lock(slow->mutex);
                        news = {{"jsonrpc", "2.0"}, {"method", "notifications/progress"}, {"params", std::move(*slow->progress)}};
                        slow->progress.reset();
                    }
                    return write(news);
                });
                return;
            }
            if (reply) send(reply->contains("error") && (*reply)["id"].is_null() ? 400 : 200, *reply);
            else response.status = 202;
        } catch (const std::exception& e) {
            send(500, rpcError(json(), -32603, e.what()));
        }
    }
};

McpServer::McpServer(json tools, std::string instructions, std::function<void()> wake) : impl_(std::make_unique<Impl>()) {
    impl_->tools        = std::move(tools);
    impl_->instructions = std::move(instructions);
    impl_->wake         = std::move(wake);
}

McpServer::~McpServer() { stop(); }

bool McpServer::start(int port, std::string& error) {
    if (running()) return true;
    Impl& s    = *impl_;
    s.stopping = false;
    s.http     = std::make_unique<httplib::Server>();
    s.http->new_task_queue = [&s] { return new Workers([&s] { if (s.stopping) s.http->stop(); }); };
    s.http->set_idle_interval(std::chrono::milliseconds(50));  // how soon the accept thread notices `stopping`
    s.http->set_accept_handler([&s](socket_t) {
        if (s.stopping) s.http->stop();
        return !s.stopping;
    });
    s.http->set_payload_max_length(4 * 1024 * 1024);
    s.http->set_keep_alive_timeout(2);
    s.http->set_socket_options([](socket_t socket) {
#ifdef _WIN32
        // Without this, Windows lets two engines listen on the same port.
        const int on = 1;
        setsockopt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof(on));
#else
        const int on = 1;
        setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
#endif
    });
    s.http->set_pre_routing_handler([&s](const httplib::Request& request, httplib::Response& response) {
        if (s.isLocal(request)) return httplib::Server::HandlerResponse::Unhandled;
        response.status = 403;
        return httplib::Server::HandlerResponse::Handled;
    });
    s.http->Post("/mcp", [&s](const httplib::Request& request, httplib::Response& response) { s.post(request, response); });
    // No server-initiated messages and no sessions.
    auto notAllowed = [](const httplib::Request&, httplib::Response& response) {
        response.status = 405;
        response.set_header("Allow", "POST");
    };
    s.http->Get("/mcp", notAllowed);
    s.http->Delete("/mcp", notAllowed);

    if (port == 0) s.port = s.http->bind_to_any_port("127.0.0.1");
    else s.port = s.http->bind_to_port("127.0.0.1", port) ? port : -1;
    if (s.port <= 0) {
        s.http.reset();
        error = "port " + std::to_string(port) + " is already in use";
        return false;
    }
    s.listener = std::thread([&s] { s.http->listen_after_bind(); });
    s.http->wait_until_ready();
    return true;
}

void McpServer::stop() {
    Impl& s = *impl_;
    if (!s.http) return;
    s.stopping = true;
    if (s.listener.joinable()) s.listener.join();
    s.http.reset();
    std::lock_guard lock(s.mutex);
    s.queue.clear();
    s.client.clear();
}

bool McpServer::running() const { return impl_->http != nullptr; }
int  McpServer::port() const { return impl_->port; }

std::string McpServer::clientName() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->client;
}

void McpServer::pump(const Handler& handler) {
    for (;;) {
        std::shared_ptr<PendingCall> call;
        {
            std::lock_guard lock(impl_->mutex);
            if (impl_->queue.empty()) return;
            call = impl_->queue.front();
            impl_->queue.pop_front();
        }
        {
            std::lock_guard lock(call->mutex);
            if (call->cancelled) continue;
            call->started = true;
            call->alive   = std::chrono::steady_clock::now();
        }
        handler(call->tool, call->args, [call](const json& result) {
            {
                std::lock_guard lock(call->mutex);
                call->result = result;
            }
            call->changed.notify_all();
        }, [call](float done, const std::string& text) {
            {
                std::lock_guard lock(call->mutex);
                call->alive = std::chrono::steady_clock::now();
                if (call->token.is_null() || !(done > call->told)) return;
                call->told     = done;
                call->progress = json{{"progressToken", call->token}, {"progress", done}, {"total", 1}, {"message", text}};
            }
            call->changed.notify_all();
        });
    }
}
