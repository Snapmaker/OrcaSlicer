#include <catch2/catch_test_macros.hpp>

#include "slic3r/Utils/GatewayService.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace Slic3r::Gateway;

namespace asio      = boost::asio;
namespace beast     = boost::beast;
namespace websocket = beast::websocket;

namespace {

struct FakeHttp final : public HttpTransport
{
    std::vector<std::string> urls;
    std::vector<std::string> posts;
    std::vector<std::string> puts;
    std::string              store_response{R"({"ok":true,"data":{"file_exists":true}})"};
    std::atomic<bool>        health_ok{true};

    HttpResponse get(const std::string& url) override
    {
        urls.push_back(url);
        if (url.find("/api/health") != std::string::npos) {
            if (!health_ok.load())
                return {404, {}, "not ready"};
            return {200,
                    R"({"status":"ok","cli_version":"1.0","components":{"ipc_server":"ok","web_server":"ok"},)"
                    R"("server_url":{"base_url":"http://127.0.0.1:8080/","home_page":"/index","device_control":""}})",
                    {}};
        }
        if (url.find("/api/cache/all") != std::string::npos)
            return {200, R"({"devices":[{"sn":"A1"}]})", {}};
        if (url.find("/api/account/profile") != std::string::npos)
            return {200, R"({"user":"u"})", {}};
        return {404, {}, "not found"};
    }

    HttpResponse post_json(const std::string& url, const std::string& body) override
    {
        posts.push_back(url + "\n" + body);
        if (url.find("/api/region") != std::string::npos)
            return {200, R"({"code":200,"data":{"region":"US","locale":"en-US","reload":true}})", {}};
        return {200, store_response, {}};
    }

    HttpResponse put_json(const std::string& url, const std::string& body) override
    {
        puts.push_back(url + "\n" + body);
        return {200, R"({"ok":true})", {}};
    }
};

struct FakeWebSocket final : public WebSocketTransport
{
    Listener                 listener;
    std::atomic<int>         connections{0};
    std::atomic<bool>        fail_first{false};
    std::vector<std::string> sent;
    std::mutex               mutex;

    void set_listener(Listener value) override { listener = std::move(value); }

    void connect(std::uint16_t port, const std::string& path) override
    {
        REQUIRE(port == 8888);
        REQUIRE(path == "/ws");
        const int connection = connections.fetch_add(1) + 1;
        if (connection == 1 && fail_first.load()) {
            listener.closed("connection refused");
            return;
        }
        listener.opened();
    }

    bool send(const std::string& message) override
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            sent.push_back(message);
        }
        const nlohmann::json request = nlohmann::json::parse(message);
        if (request.value("method", "") == "action.device.watch") {
            listener.message(nlohmann::json{{"jsonrpc", "2.0"}, {"id", request["id"]}, {"result", {{"watching", true}}}}.dump());
        } else if (request.value("method", "") == "sync.echo") {
            listener.message(nlohmann::json{{"jsonrpc", "2.0"}, {"id", request["id"]}, {"result", {{"echoed", true}}}}.dump());
        } else if (request.value("method", "") == "sync.malformed_error") {
            listener.message(
                nlohmann::json{{"jsonrpc", "2.0"}, {"id", request["id"]}, {"error", nlohmann::json{{"code", "invalid"}, {"message", 7}}}}
                    .dump());
        } else if (request.value("method", "") == "sync.unsigned_error") {
            listener.message(nlohmann::json{{"jsonrpc", "2.0"},
                                            {"id", request["id"]},
                                            {"error", nlohmann::json{{"code", 18446744073709551615ULL}, {"message", "too large"}}}}
                                 .dump());
        }
        // "sync.silent" intentionally gets no response (timeout / failure scenarios).
        return true;
    }

    void close() override
    {
        if (listener.closed)
            listener.closed("closed");
    }

    void notify(const std::string& method, const nlohmann::json& params)
    { listener.message(nlohmann::json{{"jsonrpc", "2.0"}, {"method", method}, {"params", params}}.dump()); }
};

struct BlockingFirstWebSocket final : public WebSocketTransport
{
    Listener           listener;
    std::promise<void> release_first;
    std::atomic<int>   connections{0};

    void set_listener(Listener value) override { listener = std::move(value); }

    void connect(std::uint16_t port, const std::string& path) override
    {
        REQUIRE(port == 8888);
        REQUIRE(path == "/ws");
        if (connections.fetch_add(1) == 0)
            release_first.get_future().wait();
        listener.opened();
    }

    bool send(const std::string&) override { return true; }

    void close() override
    {
        if (listener.closed)
            listener.closed("closed");
    }
};

struct UnresponsiveWebSocketServer
{
    asio::io_context                         io_context;
    asio::ip::tcp::acceptor                  acceptor{io_context, asio::ip::tcp::endpoint{asio::ip::tcp::v4(), 0}};
    websocket::stream<asio::ip::tcp::socket> stream{io_context};
    std::thread                              thread{[this] { io_context.run(); }};

    UnresponsiveWebSocketServer()
    {
        acceptor.async_accept(stream.next_layer(), [this](const boost::system::error_code& error) {
            if (error)
                return;
            stream.async_accept([this](const boost::system::error_code& handshake_error) {
                if (handshake_error)
                    stream.next_layer().close();
            });
        });
    }

    ~UnresponsiveWebSocketServer()
    {
        boost::system::error_code error;
        acceptor.close(error);
        stream.next_layer().close(error);
        io_context.stop();
        thread.join();
    }

    std::uint16_t port() const { return acceptor.local_endpoint().port(); }
};

bool wait_for_state(const GatewayService& service, ConnectionState expected)
{
    std::mutex                   mutex;
    std::condition_variable      condition;
    bool                         ready = false;
    std::thread                  waiter([&] {
        while (service.state() != expected)
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        std::lock_guard<std::mutex> lock(mutex);
        ready = true;
        condition.notify_all();
    });
    std::unique_lock<std::mutex> lock(mutex);
    const bool                   result = condition.wait_for(lock, std::chrono::seconds{2}, [&] { return ready; });
    lock.unlock();
    waiter.join();
    return result;
}

GatewayService::Dependencies make_dependencies(std::shared_ptr<ConnectionProcessManager>& process,
                                               std::shared_ptr<FakeHttp>&                 http,
                                               std::shared_ptr<FakeWebSocket>&            websocket)
{
    process   = std::make_shared<ConnectionProcessManager>(ConnectionProcessManager::Config{boost::filesystem::path{
                                                               "snapmaker_connection.exe"}},
                                                           [](const std::vector<std::string>&) {
                                                             ConnectionProcessManager::ProcessRunResult result;
                                                             result.stdout_data = "PORT:8888\r\n\r\n";
                                                             return result;
                                                           });
    http      = std::make_shared<FakeHttp>();
    websocket = std::make_shared<FakeWebSocket>();
    GatewayService::Dependencies dependencies;
    dependencies.process_manager = process;
    dependencies.http            = http;
    dependencies.websocket       = websocket;
    return dependencies;
}

struct RecordingProcessManager final : public ConnectionProcessManager
{
    std::atomic<int>           terminate_calls{0};
    std::atomic<int>           takeover_calls{0};
    std::atomic<std::uint16_t> takeover_port{0};
    std::function<bool(std::uint64_t)> probe_lock;

    using ConnectionProcessManager::ConnectionProcessManager;

    void terminate() override { terminate_calls.fetch_add(1); }

    bool should_resume_discovery(std::uint64_t pid) const override { return probe_lock && probe_lock(pid); }

    PortOwnerTakeoverResult terminate_port_owner(std::uint16_t port) override
    {
        takeover_calls.fetch_add(1);
        takeover_port.store(port);
        return PortOwnerTakeoverResult::TakenOver;
    }
};

} // namespace

TEST_CASE("GatewayService connects, handles device watch, and calls HTTP APIs", "[gateway][service]")
{
    std::shared_ptr<ConnectionProcessManager> process;
    std::shared_ptr<FakeHttp>                 http;
    std::shared_ptr<FakeWebSocket>            websocket;
    GatewayService                            service(GatewayService::Config{}, make_dependencies(process, http, websocket));

    std::atomic<int> account_changes{0};
    service.set_notification_handler("notify.account.profile_changed", [&](const nlohmann::json&) { account_changes += 1; });
    REQUIRE(service.start("zh-CN"));
    REQUIRE(wait_for_state(service, ConnectionState::Connected));
    REQUIRE(service.port() == 8888);
    REQUIRE(service.health().cli_version == "1.0");
    REQUIRE(service.web_url("home_page") == "http://127.0.0.1:8080/index");
    REQUIRE(service.web_url("device_control").empty());
    REQUIRE(service.base_url() == "http://127.0.0.1:8080/");
    REQUIRE(service.localfile_url("folder/a file.gcode") == "http://127.0.0.1:8080/localfile/folder%2Fa%20file.gcode");

    std::promise<nlohmann::json> watch_promise;
    auto                         watch_future = watch_promise.get_future();
    const std::int64_t request_id = service.watch_device({{"sn", "A1"}}, [&watch_promise](GatewayError error, const nlohmann::json& result) {
        REQUIRE(!error);
        watch_promise.set_value(result);
    });
    REQUIRE(request_id > 0);
    REQUIRE(watch_future.get().at("watching") == true);

    const auto device = service.get_device();
    REQUIRE(!device.error);
    REQUIRE(device.value.at("devices").at(0).at("sn") == "A1");

    const auto device_with_serial = service.get_device("SN 1/A");
    REQUIRE(!device_with_serial.error);
    REQUIRE(http->urls.back() == "http://127.0.0.1:8888/api/cache/all/SN%201%2FA");

    const auto account = service.get_account();
    REQUIRE(!account.error);
    REQUIRE(account.value.at("user") == "u");

    const auto store = service.store_preprint_context("store-id", {{"file_path", "C:/tmp/a.gcode"}, {"file_name", "a.gcode"}});
    REQUIRE(!store.error);
    REQUIRE(store.ok);
    REQUIRE(store.file_exists);
    REQUIRE(http->posts.size() == 1);
    const auto posted = nlohmann::json::parse(http->posts[0].substr(http->posts[0].find('\n') + 1));
    REQUIRE(http->posts[0].substr(0, http->posts[0].find('\n')) == "http://127.0.0.1:8080/api/store");
    REQUIRE(posted.at("id") == "store-id");
    REQUIRE_FALSE(posted.contains("ttl_seconds"));
    REQUIRE(posted.at("payload").at("file_path") == "C:/tmp/a.gcode");
    REQUIRE(posted.at("payload").at("file_name") == "a.gcode");

    http->store_response    = R"({"ok":true,"data":{"file_exists":false}})";
    const auto missing_file = service.store_preprint_context("store-id", {{"file_path", "C:/tmp/missing.gcode"}});
    REQUIRE(missing_file.ok);
    REQUIRE_FALSE(missing_file.file_exists);

    http->store_response           = R"({"code":200,"data":{"file_path":"C:/tmp/missing.gcode"},"meta":{"file_exists":false}})";
    const auto legacy_missing_file = service.store_preprint_context("store-id", {{"file_path", "C:/tmp/missing.gcode"}});
    REQUIRE(legacy_missing_file.ok);
    REQUIRE_FALSE(legacy_missing_file.file_exists);

    http->store_response    = R"({"ok":false})";
    const auto failed_store = service.store_preprint_context("store-id", {{"file_path", "C:/tmp/a.gcode"}});
    REQUIRE_FALSE(failed_store.ok);
    REQUIRE(failed_store.error.code == GatewayErrorCode::InvalidResponse);

    const auto invalid_request = service.store_preprint_context("", nlohmann::json::object());
    REQUIRE(invalid_request.error.code == GatewayErrorCode::InvalidRequest);
    REQUIRE(http->posts.size() == 4);

    websocket->notify("notify.account.profile_changed", {{"reason", "login"}});
    REQUIRE(account_changes.load() == 1);

    service.stop();
    REQUIRE(service.state() == ConnectionState::Disconnected);
}

TEST_CASE("GatewayService updates the CLI region", "[gateway][service]")
{
    std::shared_ptr<ConnectionProcessManager> process;
    std::shared_ptr<FakeHttp>                 http;
    std::shared_ptr<FakeWebSocket>            websocket;
    GatewayService                            service(GatewayService::Config{}, make_dependencies(process, http, websocket));

    REQUIRE(service.start("zh-CN"));
    REQUIRE(wait_for_state(service, ConnectionState::Connected));

    const auto result = service.set_region("US");
    REQUIRE(!result.error);
    REQUIRE(http->posts.size() == 1);
    const auto posted = nlohmann::json::parse(http->posts[0].substr(http->posts[0].find('\n') + 1));
    REQUIRE(http->posts[0].substr(0, http->posts[0].find('\n')) == "http://127.0.0.1:8080/api/region");
    REQUIRE(posted.at("region") == "US");
    REQUIRE(posted.size() == 1);

    const auto invalid_region = service.set_region("");
    REQUIRE(invalid_region.error.code == GatewayErrorCode::InvalidRequest);
    REQUIRE(http->posts.size() == 1);

    service.stop();
}

TEST_CASE("GatewayService pushes app config keys to the CLI", "[gateway][service]")
{
    std::shared_ptr<ConnectionProcessManager> process;
    std::shared_ptr<FakeHttp>                 http;
    std::shared_ptr<FakeWebSocket>            websocket;
    GatewayService                            service(GatewayService::Config{}, make_dependencies(process, http, websocket));

    REQUIRE(service.start("zh-CN"));
    REQUIRE(wait_for_state(service, ConnectionState::Connected));

    const auto result = service.set_app_config("enable_model_station", true);
    REQUIRE(!result.error);
    REQUIRE(http->puts.size() == 1);
    const auto put_body = nlohmann::json::parse(http->puts[0].substr(http->puts[0].find('\n') + 1));
    REQUIRE(http->puts[0].substr(0, http->puts[0].find('\n')) == "http://127.0.0.1:8080/api/config");
    REQUIRE(put_body.at("enable_model_station") == true);
    REQUIRE(put_body.size() == 1);

    const auto invalid_key = service.set_app_config("", true);
    REQUIRE(invalid_key.error.code == GatewayErrorCode::InvalidRequest);
    REQUIRE(http->puts.size() == 1);

    service.stop();
}

TEST_CASE("GatewayService concurrent stops are idempotent", "[gateway][service][lifecycle]")
{
    std::shared_ptr<ConnectionProcessManager> process;
    std::shared_ptr<FakeHttp>                 http;
    std::shared_ptr<FakeWebSocket>            websocket;
    GatewayService                            service(GatewayService::Config{}, make_dependencies(process, http, websocket));

    REQUIRE(service.start("zh-CN"));
    REQUIRE(wait_for_state(service, ConnectionState::Connected));

    std::vector<std::thread> stoppers;
    stoppers.reserve(4);
    for (int index = 0; index < 4; ++index)
        stoppers.emplace_back([&] { service.stop(); });
    for (std::thread& stopper : stoppers)
        stopper.join();

    REQUIRE(service.state() == ConnectionState::Disconnected);
}

TEST_CASE("GatewayWebSocketTransport teardown destroys the stream before io_context", "[gateway][service][lifecycle]")
{
    std::atomic<bool>         closed{false};
    GatewayWebSocketTransport transport;
    transport.set_listener({{}, {}, [&closed](const std::string&) { closed = true; }});

    transport.connect(1, "/ws");
    transport.close();

    REQUIRE(closed.load());
}

TEST_CASE("GatewayWebSocketTransport drains a connected websocket before teardown", "[gateway][service][lifecycle]")
{
    UnresponsiveWebSocketServer server;
    std::promise<void>          opened;
    auto                        opened_future = opened.get_future();
    std::atomic<bool>           closed{false};
    GatewayWebSocketTransport   transport;
    transport.set_listener({[&opened] { opened.set_value(); }, {}, [&closed](const std::string&) { closed = true; }});

    transport.connect(server.port(), "/ws");
    REQUIRE(opened_future.wait_for(std::chrono::seconds{2}) == std::future_status::ready);

    std::thread sender([&transport, &closed] {
        while (!closed.load(std::memory_order_relaxed)) {
            if (!transport.send(std::string(128, 'x')))
                break;
            std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
    });
    transport.close();
    sender.join();

    REQUIRE(closed.load());
}

TEST_CASE("GatewayService reconnects after the first websocket failure", "[gateway][service]")
{
    std::shared_ptr<ConnectionProcessManager> process;
    std::shared_ptr<FakeHttp>                 http;
    std::shared_ptr<FakeWebSocket>            websocket;
    GatewayService::Config                    config;
    config.reconnect.initial_delay = std::chrono::milliseconds{1};
    config.reconnect.max_delay     = std::chrono::milliseconds{1};
    GatewayService service(config, make_dependencies(process, http, websocket));
    websocket->fail_first = true;

    REQUIRE(service.start("en-US"));
    REQUIRE(wait_for_state(service, ConnectionState::Connected));
    REQUIRE(service.wait_for_connected(std::chrono::milliseconds{100}));
    REQUIRE(websocket->connections.load() >= 2);
    service.stop();
}

TEST_CASE("GatewayService exposes health page URLs before the websocket connects", "[gateway][service]")
{
    auto manager   = std::make_shared<ConnectionProcessManager>(ConnectionProcessManager::Config{boost::filesystem::path{
                                                                    "snapmaker_connection.exe"}},
                                                                [](const std::vector<std::string>&) {
                                                                  ConnectionProcessManager::ProcessRunResult result;
                                                                  result.stdout_data = "PORT:8888\r\n\r\n";
                                                                  return result;
                                                                });
    auto http      = std::make_shared<FakeHttp>();
    auto websocket = std::make_shared<BlockingFirstWebSocket>();

    GatewayService::Config config;
    config.health_timeout = std::chrono::seconds{10};
    GatewayService::Dependencies dependencies;
    dependencies.process_manager = manager;
    dependencies.http            = http;
    dependencies.websocket       = websocket;
    GatewayService service(config, std::move(dependencies));

    REQUIRE(service.start("zh-CN"));
    bool health_ready = false;
    for (int i = 0; i < 10000; ++i) {
        if (service.port() == 8888 && !service.health().cli_version.empty()) {
            health_ready = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
    REQUIRE(health_ready);
    REQUIRE(service.state() == ConnectionState::Connecting);
    REQUIRE(service.web_url("home_page") == "http://127.0.0.1:8080/index");

    websocket->release_first.set_value();
    REQUIRE(wait_for_state(service, ConnectionState::Connected));
    service.stop();
}

TEST_CASE("GatewayService force-kills the stale CLI process when a reconnect attempt times out", "[gateway][service]")
{
    auto manager    = std::make_shared<RecordingProcessManager>(ConnectionProcessManager::Config{boost::filesystem::path{
                                                                    "snapmaker_connection.exe"}},
                                                                [](const std::vector<std::string>&) {
                                                                 ConnectionProcessManager::ProcessRunResult result;
                                                                 result.stdout_data = "PORT:8888\r\n\r\n";
                                                                 return result;
                                                                });
    auto http       = std::make_shared<FakeHttp>();
    auto websocket  = std::make_shared<FakeWebSocket>();
    http->health_ok = false; // every health check fails, so each connect attempt times out

    GatewayService::Config config;
    config.health_timeout          = std::chrono::milliseconds{50};
    config.reconnect.initial_delay = std::chrono::milliseconds{1};
    config.reconnect.max_delay     = std::chrono::milliseconds{1};

    GatewayService::Dependencies dependencies;
    dependencies.process_manager = manager;
    dependencies.http            = http;
    dependencies.websocket       = websocket;
    GatewayService service(config, std::move(dependencies));

    REQUIRE(service.start("zh-CN"));
    // The default grace window is two failed health checks, so takeover lands on the second timeout.
    for (int i = 0; i < 2000 && manager->takeover_calls.load() == 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds{1});
    // The first reconnect attempt terminates before the takeover happens, so terminate is already observable here.
    REQUIRE(manager->terminate_calls.load() >= 1);
    REQUIRE(manager->takeover_port.load() == 8888);
    REQUIRE(manager->takeover_calls.load() >= 1);
    service.stop();
}

TEST_CASE("GatewayService passively probes invalid lock cards without takeover", "[gateway][service][lock]")
{
    // Each entry represents a completed discovery attempt. Zero simulates a probe failure.
    std::vector<std::uint64_t> owners;
    std::atomic<std::size_t>   attempts{0};
    auto                       discover = [&](const std::vector<std::string>&) {
        const auto                                 index = attempts.fetch_add(1);
        ConnectionProcessManager::ProcessRunResult result;
        if (index >= owners.size())
            result.stdout_data = "PORT:8888\r\n\r\n";
        else if (owners[index] == 0)
            result.launch_failed = true;
        else {
            result.timed_out              = true;
            result.invalid_card_owner_pid = owners[index];
        }
        return result;
    };
    const ConnectionProcessManager::Config process_config{"SnapmakerControl", "SnapmakerControl.app"};
    auto manager = std::make_shared<RecordingProcessManager>(process_config, discover);
    GatewayService::Config                 config;
    config.reconnect.initial_delay = std::chrono::milliseconds{1};
    config.reconnect.max_delay     = std::chrono::milliseconds{2};
    GatewayService::Dependencies dependencies;
    dependencies.process_manager = manager;
    dependencies.http            = std::make_shared<FakeHttp>();
    dependencies.websocket       = std::make_shared<FakeWebSocket>();
    SECTION("three timeouts switch to read-only probes until recovery, then reset the same owner's retry budget")
    {
        owners = {42, 42, 42, 42, 42};
        std::vector<std::uint64_t> probed_pids;
        std::vector<std::size_t>   attempts_at_probe;
        manager->probe_lock = [&](std::uint64_t pid) {
            probed_pids.push_back(pid);
            attempts_at_probe.push_back(attempts.load());
            return probed_pids.size() == 3;
        };
        config.invalid_card_probe_interval = std::chrono::milliseconds{5};
        GatewayService service(config, std::move(dependencies));
        REQUIRE(service.start("en-US"));
        const auto before_recovery = std::chrono::steady_clock::now();
        REQUIRE(service.wait_for_connected(std::chrono::seconds{4}));
        CHECK(std::chrono::steady_clock::now() - before_recovery < std::chrono::seconds{2});
        service.stop();
        CHECK(probed_pids == std::vector<std::uint64_t>{42, 42, 42});
        CHECK(attempts_at_probe == std::vector<std::size_t>{3, 3, 3});
        REQUIRE(attempts.load() == 6);
        CHECK(manager->terminate_calls.load() == 0);
    }
    SECTION("stop interrupts the default thirty-second wait without starting another discovery")
    {
        owners = {42, 42, 42};
        std::promise<void> waiting;
        auto               ready = waiting.get_future();
        std::atomic<int>   probes{0};
        manager->probe_lock = [&](std::uint64_t) {
            ++probes;
            return false;
        };
        REQUIRE(config.invalid_card_probe_interval == std::chrono::seconds{30});
        GatewayService service(config, std::move(dependencies));
        service.set_state_callback([&](ConnectionState state, const GatewayError& error) {
            if (state == ConnectionState::Disconnected && error.code == GatewayErrorCode::ReconnectFailed &&
                attempts.load() == 3)
                waiting.set_value();
        });
        REQUIRE(service.start("en-US"));
        REQUIRE(ready.wait_for(std::chrono::seconds{2}) == std::future_status::ready);
        CHECK_FALSE(service.wait_for_connected(std::chrono::milliseconds{30}));
        CHECK(service.state() == ConnectionState::Disconnected);
        const auto before_stop = std::chrono::steady_clock::now();
        service.stop();
        CHECK(std::chrono::steady_clock::now() - before_stop < std::chrono::seconds{2});
        CHECK(attempts.load() == 3);
        CHECK(probes.load() == 0);
        CHECK(manager->terminate_calls.load() == 0);
    }
    SECTION("a new PID or another discovery error resets the streak")
    {
        owners = {42, 42, 53, 53, 0, 0, 0, 0, 53, 53};
        GatewayService service(config, std::move(dependencies));
        REQUIRE(service.start("en-US"));
        REQUIRE(service.wait_for_connected(std::chrono::seconds{2}));
        REQUIRE(attempts.load() == owners.size() + 1);
        CHECK(manager->terminate_calls.load() == 4);
    }
    CHECK(manager->takeover_calls.load() == 0);
}

TEST_CASE("GatewayService clears cached endpoints after websocket disconnect", "[gateway][service]")
{
    std::shared_ptr<ConnectionProcessManager> process;
    std::shared_ptr<FakeHttp>                 http;
    std::shared_ptr<FakeWebSocket>            websocket;
    GatewayService::Config                    config;
    config.reconnect.initial_delay = std::chrono::milliseconds{1};
    config.reconnect.max_delay     = std::chrono::milliseconds{1};
    config.reconnect.max_attempts  = 1;
    GatewayService service(config, make_dependencies(process, http, websocket));

    REQUIRE(service.start("zh-CN"));
    REQUIRE(wait_for_state(service, ConnectionState::Connected));
    REQUIRE_FALSE(service.web_url("home_page").empty());

    websocket->listener.closed("connection lost");
    REQUIRE(wait_for_state(service, ConnectionState::Disconnected));
    REQUIRE(service.port() == 0);
    REQUIRE(service.base_url().empty());
    REQUIRE(service.web_url("home_page").empty());
    REQUIRE(service.localfile_url("a.gcode").empty());
}

TEST_CASE("GatewayService bounded wait fails when the gateway cannot start", "[gateway][service]")
{
    std::shared_ptr<ConnectionProcessManager> process =
        std::make_shared<ConnectionProcessManager>(ConnectionProcessManager::Config{boost::filesystem::path{"snapmaker_connection.exe"}},
                                                   [](const std::vector<std::string>&) {
                                                       ConnectionProcessManager::ProcessRunResult result;
                                                       result.launch_failed = true;
                                                       return result;
                                                   });

    GatewayService::Config config;
    config.reconnect.initial_delay = std::chrono::milliseconds{1};
    config.reconnect.max_delay     = std::chrono::milliseconds{1};
    GatewayService::Dependencies dependencies;
    dependencies.process_manager = process;
    dependencies.http            = std::make_shared<FakeHttp>();
    dependencies.websocket       = std::make_shared<FakeWebSocket>();
    GatewayService service(config, dependencies);

    REQUIRE(service.start("en-US"));
    REQUIRE_FALSE(service.wait_for_connected(std::chrono::milliseconds{20}));
    REQUIRE(service.localfile_url("a.gcode").empty());
    service.stop();
}

TEST_CASE("request_sync returns the rpc result", "[gateway][service][sync]")
{
    std::shared_ptr<ConnectionProcessManager> process;
    std::shared_ptr<FakeHttp>                 http;
    std::shared_ptr<FakeWebSocket>            websocket;
    GatewayService                            service(GatewayService::Config{}, make_dependencies(process, http, websocket));

    REQUIRE(service.start("zh-CN"));
    REQUIRE(wait_for_state(service, ConnectionState::Connected));

    const auto result = service.request_sync("sync.echo", nlohmann::json::object(), std::chrono::milliseconds{1000});
    REQUIRE_FALSE(result.error);
    REQUIRE(result.value.at("echoed") == true);

    service.stop();
}

TEST_CASE("request_sync tolerates malformed rpc error fields", "[gateway][service][sync]")
{
    std::shared_ptr<ConnectionProcessManager> process;
    std::shared_ptr<FakeHttp>                 http;
    std::shared_ptr<FakeWebSocket>            websocket;
    GatewayService                            service(GatewayService::Config{}, make_dependencies(process, http, websocket));

    REQUIRE(service.start("zh-CN"));
    REQUIRE(wait_for_state(service, ConnectionState::Connected));

    const auto result = service.request_sync("sync.malformed_error", nlohmann::json::object(), std::chrono::milliseconds{1000});
    REQUIRE(result.error);
    REQUIRE(result.error.code == GatewayErrorCode::RpcError);
    REQUIRE(result.error.message == "JSON-RPC error");
    REQUIRE(result.error.rpc_code == 0);

    const auto unsigned_error = service.request_sync("sync.unsigned_error", nlohmann::json::object(), std::chrono::milliseconds{1000});
    REQUIRE(unsigned_error.error);
    REQUIRE(unsigned_error.error.code == GatewayErrorCode::RpcError);
    REQUIRE(unsigned_error.error.rpc_code == 2147483647);

    service.stop();
}

TEST_CASE("request_sync times out when nothing answers", "[gateway][service][sync]")
{
    std::shared_ptr<ConnectionProcessManager> process;
    std::shared_ptr<FakeHttp>                 http;
    std::shared_ptr<FakeWebSocket>            websocket;
    GatewayService                            service(GatewayService::Config{}, make_dependencies(process, http, websocket));

    REQUIRE(service.start("zh-CN"));
    REQUIRE(wait_for_state(service, ConnectionState::Connected));

    const auto start   = std::chrono::steady_clock::now();
    const auto result  = service.request_sync("sync.silent", nlohmann::json::object(), std::chrono::milliseconds{200});
    const auto elapsed = std::chrono::steady_clock::now() - start;
    REQUIRE(result.error);
    REQUIRE(result.error.code == GatewayErrorCode::TransportError);
    REQUIRE(result.error.message.find("timed out") != std::string::npos);
    REQUIRE(elapsed < std::chrono::seconds{2});

    service.stop();
}

TEST_CASE("request_sync fails fast when the websocket drops while waiting", "[gateway][service][sync]")
{
    std::shared_ptr<ConnectionProcessManager> process;
    std::shared_ptr<FakeHttp>                 http;
    std::shared_ptr<FakeWebSocket>            websocket;
    GatewayService                            service(GatewayService::Config{}, make_dependencies(process, http, websocket));

    REQUIRE(service.start("zh-CN"));
    REQUIRE(wait_for_state(service, ConnectionState::Connected));

    std::atomic<int>       error_code{-1};
    std::atomic<long long> elapsed_ms{0};
    std::thread            caller([&] {
        const auto start  = std::chrono::steady_clock::now();
        const auto result = service.request_sync("sync.silent", nlohmann::json::object(), std::chrono::milliseconds{10000});
        const auto end    = std::chrono::steady_clock::now();
        elapsed_ms        = std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
        if (result.error)
            error_code = static_cast<int>(result.error.code);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds{100});
    websocket->close(); // fail_pending must complete the sync request directly, not via the dispatcher

    caller.join();
    REQUIRE(error_code.load() == static_cast<int>(GatewayErrorCode::NotConnected));
    REQUIRE(elapsed_ms.load() < 3000); // nowhere near the 10 s timeout

    service.stop();
}

TEST_CASE("request_sync fails fast when the service stops while waiting", "[gateway][service][sync]")
{
    std::shared_ptr<ConnectionProcessManager> process;
    std::shared_ptr<FakeHttp>                 http;
    std::shared_ptr<FakeWebSocket>            websocket;
    GatewayService                            service(GatewayService::Config{}, make_dependencies(process, http, websocket));

    REQUIRE(service.start("zh-CN"));
    REQUIRE(wait_for_state(service, ConnectionState::Connected));

    std::atomic<int>       error_code{-1};
    std::atomic<long long> elapsed_ms{0};
    std::thread            caller([&] {
        const auto start  = std::chrono::steady_clock::now();
        const auto result = service.request_sync("sync.silent", nlohmann::json::object(), std::chrono::milliseconds{10000});
        const auto end    = std::chrono::steady_clock::now();
        elapsed_ms        = std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
        if (result.error)
            error_code = static_cast<int>(result.error.code);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds{100});
    service.stop(); // fail_pending must complete the sync request directly, not via the dispatcher

    caller.join();
    const int code = error_code.load();
    REQUIRE((code == static_cast<int>(GatewayErrorCode::NotConnected) || code == static_cast<int>(GatewayErrorCode::Cancelled)));
    REQUIRE(elapsed_ms.load() < 3000); // nowhere near the 10 s timeout
}

TEST_CASE("GatewayService stop terminates the CLI only when asked", "[gateway][service][lifecycle]")
{
    for (const bool terminate_cli : {false, true}) {
        DYNAMIC_SECTION("terminate_cli=" << terminate_cli)
        {
            std::shared_ptr<ConnectionProcessManager> unused;
            std::shared_ptr<FakeHttp>                 http;
            std::shared_ptr<FakeWebSocket>            websocket;
            GatewayService::Dependencies              dependencies = make_dependencies(unused, http, websocket);
            auto manager = std::make_shared<RecordingProcessManager>(ConnectionProcessManager::Config{boost::filesystem::path{
                                                                         "snapmaker_connection.exe"}},
                                                                     [](const std::vector<std::string>&) {
                                                                         ConnectionProcessManager::ProcessRunResult result;
                                                                         result.stdout_data = "PORT:8888\r\n\r\n";
                                                                         return result;
                                                                     });
            dependencies.process_manager = manager;
            GatewayService service(GatewayService::Config{}, std::move(dependencies));

            REQUIRE(service.start("en-US"));
            REQUIRE(wait_for_state(service, ConnectionState::Connected));
            REQUIRE(manager->terminate_calls.load() == 0);

            service.stop(terminate_cli);
            REQUIRE(manager->terminate_calls.load() == (terminate_cli ? 1 : 0));
            service.stop(terminate_cli); // second stop is a no-op
            REQUIRE(manager->terminate_calls.load() == (terminate_cli ? 1 : 0));
        }
    }
}
