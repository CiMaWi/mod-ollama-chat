// Server-free game-boundary proof: production helper plus a short synthetic local HTTP peer.
// No worldserver, game objects, native provider, authority or delivery proof is involved.
#include "mod-ollama-chat_bridge.h"
#include "mod-ollama-chat_bridge_json.h"
#define httplib ollamachat_httplib
#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <limits>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <thread>
#include <vector>

#include "../src/httplib.h"

#ifndef _WIN64
#include <signal.h>
#include <sys/wait.h>
#endif

// Include the production translation unit once so the standalone harness can
// exercise its private deadline transport with blocked sends and injected connect waits.
// The regular build compiles this source normally; no test API is exported.
#include "../src/mod-ollama-chat_httpclient.cpp"

// The unit's configuration values; tests/doubles stands in for the core headers its includes name.
uint32_t g_HttpTimeoutSeconds = 0;
bool g_DebugEnabled = true;

namespace
{
unsigned checks = 0;

void Check(bool condition, char const* label)
{
    ++checks;
    if (!condition)
        throw std::runtime_error(label);
}

OllamaBridge::Settings Settings()
{
    return {"fixture-main", "fixture-a", "http://127.0.0.1:47800", "synthetic-not-a-real-link-token"};
}

OllamaBridge::Request Request()
{
    OllamaBridge::Request request;
    request.epoch = "fixture-epoch-a";
    request.requestId = "generation-1";
    request.deadline = OllamaBridge::CaptureDeadline({1000000, 10000}, 10000);
    request.controllerGuid = 9007199254740993ULL;
    request.botGuid = std::numeric_limits<uint64_t>::max();
    request.input.speakerGuid = request.controllerGuid;
    request.input.channel = "party";
    request.input.text = "Stay by me.\n\"quoted\"\\";
    request.input.memory = "We met by the inn.\\";
    request.input.groupScope = "party:9007199254740993";
    request.input.speakerControlsBot = true;
    request.input.directAddress = true;
    request.input.observations = {"A visible mark: star", "Someone said \"wait\"."};
    request.input.party = {{request.botGuid, "Fixture \"Bot\"", "healer", 80, request.controllerGuid}};
    return request;
}

nlohmann::json Reply(OllamaBridge::Settings const& settings, OllamaBridge::Request const& request)
{
    return {{"version", 1},
            {"instance", settings.instance},
            {"provider", settings.provider},
            {"epoch", request.epoch},
            {"requestId", request.requestId},
            {"deadlineUnixMs", request.deadline.unixMs},
            {"type", "generation.result"},
            {"text", "I shall wait here."}};
}

void BoundaryChecks()
{
    using namespace OllamaBridge;
    auto settings = Settings();
    auto request = Request();
    Clock const now{1000000, 10000};
    Check(ValidSettings(settings), "synthetic settings accepted");
    for (auto const* bad : {"http://localhost:47800", "https://127.0.0.1", "http://127.0.0.1/", "http://127.0.0.1:0",
                            "http://127.0.0.1:65536", "http://127.0.0.1:80?q=x", "http://127.0.0.1@elsewhere",
                            "http://127.0.0.10", "http://127.0.0.1:1/path"})
        Check(!ValidEndpoint(bad), "endpoint rejected");
    Check(ValidEndpoint("http://127.0.0.1") && ValidEndpoint("http://127.0.0.1:65535"), "endpoint limits");
    Check(!ValidIdentifier("_bad") && !ValidIdentifier(std::string(129, 'x')), "identifier limits");
    auto const headers = Headers(settings);
    Check(headers.size() == 1 && headers[0].first == "Authorization" && headers[0].second == "Bearer " + settings.token,
          "local bearer header");
    settings.token += "\r\nInjected: value";
    Check(Headers(settings).empty(), "header injection rejected");
    settings = Settings();
    settings.token.clear();
    Check(!ValidSettings(settings) && Headers(settings).empty(), "missing token rejected");
    settings = Settings();

    std::string body;
    Check(Build(settings, request, now, body), "generation build");
    auto const wire = nlohmann::json::parse(body);
    Check(wire["controllerGuid"] == "9007199254740993" && wire["botGuid"] == "18446744073709551615",
          "uint64 GUID strings");
    Check(wire["input"]["text"] == request.input.text && !wire["input"].contains("systemPrompt") &&
              !wire["input"].contains("persona") && !wire["input"].contains("personaCard") &&
              wire["input"]["memory"] == request.input.memory &&
              wire["input"]["party"][0]["name"] == request.input.party[0].name &&
              wire["input"]["observations"] == request.input.observations,
          "escaped owned context");
    Check(body.find(settings.token) == std::string::npos, "token absent from JSON");
    auto const savedSettings = settings;
    auto const savedRequest = request;
    settings.endpoint = "http://127.0.0.1:9";
    request.input.text = "reload changed original values";
    std::string snapshot;
    Check(Build(savedSettings, savedRequest, now, snapshot) && snapshot == body, "owned snapshot immutable");
    settings = Settings();
    request = Request();

    auto reply = Reply(settings, request);
    Check(Parse(settings, request, reply.dump(), now).ok, "valid result");
    for (auto const* key : {"instance", "provider", "epoch", "requestId", "type"})
    {
        auto wrong = reply;
        wrong[key] = "wrong";
        Check(!Parse(settings, request, wrong.dump(), now).ok, "wrong response identity or type");
        wrong.erase(key);
        Check(!Parse(settings, request, wrong.dump(), now).ok, "missing response identity or type");
    }
    auto wrong = reply;
    wrong["version"] = 1.0;
    Check(!Parse(settings, request, wrong.dump(), now).ok, "float version rejected");
    wrong = reply;
    wrong["deadlineUnixMs"] = request.deadline.unixMs + 1;
    Check(!Parse(settings, request, wrong.dump(), now).ok, "extended deadline rejected");
    wrong["deadlineUnixMs"] = std::to_string(request.deadline.unixMs);
    Check(!Parse(settings, request, wrong.dump(), now).ok, "string deadline rejected");
    wrong = reply;
    wrong["commands"] = nlohmann::json::array();
    Check(!Parse(settings, request, wrong.dump(), now).ok, "unexpected commands rejected");
    wrong = reply;
    wrong["type"] = "command";
    Check(!Parse(settings, request, wrong.dump(), now).ok, "command response rejected");
    wrong = reply;
    wrong.erase("text");
    wrong["type"] = "failure";
    wrong["code"] = "unavailable";
    Check(Parse(settings, request, wrong.dump(), now).error == "bridge_terminal_failure", "terminal failure");
    for (auto const& text : {std::string(), std::string(" \n\t"), std::string(4097, 'x'), std::string("a\0b", 3)})
    {
        wrong = reply;
        wrong["text"] = text;
        Check(!Parse(settings, request, wrong.dump(), now).ok, "invalid response text");
    }
    wrong = reply;
    wrong["text"] = std::string(4096, 'x');
    Check(Parse(settings, request, wrong.dump(), now).ok, "exact text cap");
    // DS.14 (b): a generation result carries exactly one of text and "silent": true, in the same eight keys.
    auto const spoken = Parse(settings, request, reply.dump(), now);
    Check(spoken.ok && !spoken.silent && spoken.text == "I shall wait here.", "DS.14: a text answer is not silent");
    auto silentReply = reply;
    silentReply.erase("text");
    silentReply["silent"] = true;
    auto const silent = Parse(settings, request, silentReply.dump(), now);
    Check(silent.ok && silent.silent && silent.text.empty() && silent.error.empty(),
          "DS.14: an action-only answer parsed as silent");
    for (auto const& value : {nlohmann::json(false), nlohmann::json(1), nlohmann::json("true"), nlohmann::json()})
    {
        wrong = silentReply;
        wrong["silent"] = value;
        auto const refused = Parse(settings, request, wrong.dump(), now);
        Check(!refused.ok && !refused.silent && refused.error == "bridge_invalid_response",
              "DS.14: silent only as true");
    }
    wrong = reply;
    wrong["silent"] = true;
    Check(!Parse(settings, request, wrong.dump(), now).ok, "DS.14: text and silent together malformed");
    wrong = reply;
    wrong.erase("text");
    Check(!Parse(settings, request, wrong.dump(), now).ok, "DS.14: neither text nor silent malformed");
    wrong = silentReply;
    wrong["mood"] = "calm";
    Check(!Parse(settings, request, wrong.dump(), now).ok, "DS.14: a silent answer with an extra key malformed");
    wrong = silentReply;
    wrong.erase("silent");
    wrong["silent"] = true;
    wrong["type"] = "failure";
    Check(!Parse(settings, request, wrong.dump(), now).ok, "DS.14: silent only on a generation result");
    Check(!Parse(settings, request, "{broken" + settings.token, now).ok, "malformed reply");
    Check(Parse(settings, request, "{broken" + settings.token, now).error.find(settings.token) == std::string::npos,
          "fixed parse error");
    Check(!Parse(settings, request, std::string(MaxResponseBytes + 1, 'x'), now).ok, "response cap before parse");
    std::string duplicate = reply.dump();
    duplicate.insert(1, "\"version\":1,");
    Check(!Parse(settings, request, duplicate, now).ok, "duplicate response key");
    std::string const nested = std::string(32, '[') + "0" + std::string(32, ']');
    Check(!Parse(settings, request, nested, now).ok, "depth bound");
    Check(!Parse(settings, request, reply.dump(), {1009999, 20000}).ok, "monotonic exact expiry");
    Check(!Parse(settings, request, reply.dump(), {1010000, 19999}).ok, "UTC exact expiry");
    Check(!Parse(settings, request, reply.dump(), {900000, 20000}).ok, "UTC rollback cannot extend");
    Check(Parse(settings, request, reply.dump(), {900000, 19999}).ok, "rollback keeps monotonic remainder");
    Check(CaptureDeadline(now, MaxLifetimeMs + 1).unixMs == 0 &&
              CaptureDeadline({std::numeric_limits<int64_t>::max(), 1}, 1).unixMs == 0,
          "deadline limits");

    request.input.text = std::string(4097, 'x');
    Check(!Build(settings, request, now, body) && body.empty(), "request text cap");
    request = Request();
    request.controllerGuid = 0;
    Check(!Build(settings, request, now, body), "no fabricated controller");
    request = Request();
    request.input.text = std::string(1, '\xff');
    Check(!Build(settings, request, now, body), "invalid UTF8 rejected");
    request = Request();
    request.input.observations.assign(33, "visible");
    Check(!Build(settings, request, now, body), "observation count cap");
    request = Request();
    request.input.party.push_back(request.input.party.front());
    Check(!Build(settings, request, now, body), "duplicate participant rejected");
    request = Request();
    request.input.memory.assign(8192, '\\');
    request.input.observations.assign(32, std::string(1024, '\\'));
    Check(!Build(settings, request, now, body) && body.empty(), "encoded request byte cap");
}

// LCB6a: one failure answers only its own request; the next bot's turn reaches the bridge (the circuit is gone).
void GenerateChecks()
{
    using namespace OllamaBridge;
    auto const settings = Settings();
    auto const request = Request();
    auto next = Request();
    next.requestId = "generation-2";
    next.botGuid = 9007199254740995ULL;
    next.input.party = {{next.botGuid, "Second Bot", "tank", 80, next.controllerGuid}};
    Clock now{1000000, 10000};
    unsigned calls = 0;
    auto readClock = [&] { return now; };
    auto fail = [&](OllamaBridge::Settings const&, std::string const&, int64_t remaining)
    {
        ++calls;
        Check(remaining == 10000, "bounded generation transport budget");
        return OllamaHttpResult{0, {}, "synthetic transport failure"};
    };
    auto answer = [&](OllamaBridge::Request const& asked)
    {
        return [&, asked](OllamaBridge::Settings const&, std::string const&, int64_t)
        {
            ++calls;
            return OllamaHttpResult{200, Reply(settings, asked).dump(), {}};
        };
    };
    Check(!Generate(settings, request, readClock, fail).ok && calls == 1, "one HTTP failure");
    Check(Generate(settings, next, readClock, answer(next)).ok && calls == 2,
          "one transport failure does not stop the next bot's turn");
    auto broken = [&](OllamaBridge::Settings const&, std::string const&, int64_t)
    {
        ++calls;
        return OllamaHttpResult{200, "{broken", {}};
    };
    auto const malformed = Generate(settings, request, readClock, broken);
    Check(!malformed.ok && malformed.error == "bridge_invalid_response" && calls == 3, "a malformed reply refused");
    Check(Generate(settings, next, readClock, answer(next)).ok && calls == 4,
          "one malformed reply does not stop the next bot's turn");
    auto refusal = Reply(settings, request);
    refusal.erase("text");
    refusal["type"] = "failure";
    refusal["code"] = "unavailable";
    auto failed = [&](OllamaBridge::Settings const&, std::string const&, int64_t)
    {
        ++calls;
        return OllamaHttpResult{200, refusal.dump(), {}};
    };
    Check(Generate(settings, request, readClock, failed).error == "bridge_terminal_failure" && calls == 5,
          "a failure reply answers its own request");
    Check(Generate(settings, next, readClock, answer(next)).ok && calls == 6,
          "one failure reply does not stop the next bot's turn");
    now = {900000, 20000};
    Check(!Generate(settings, request, readClock, fail).ok && calls == 6, "expired work skips transport");
    now = {1000000, 10000};
    auto throws = [](OllamaBridge::Settings const&, std::string const&, int64_t) -> OllamaHttpResult
    { throw std::runtime_error("remote credential-like text"); };
    Check(Generate(settings, request, readClock, throws).error == "bridge_unavailable", "fixed throw reason");
    auto slow = [&](OllamaBridge::Settings const&, std::string const&, int64_t)
    {
        now = {900000, 20000};
        return OllamaHttpResult{200, Reply(settings, request).dump(), {}};
    };
    Check(!Generate(settings, request, readClock, slow).ok, "late response rejected");
}

// LCB6a: the wire checks every bridge file shares (mod-ollama-chat_bridge_json.h).
void JsonChecks()
{
    using namespace OllamaBridge;
    Check(StrictParse(R"({"a":[{"b":1}]})").at("a").at(0).at("b") == 1, "strict parse reads a nested document");
    auto throwsOn = [](std::string const& body)
    {
        try
        {
            StrictParse(body);
        }
        catch (std::exception const&)
        {
            return true;
        }
        return false;
    };
    Check(throwsOn(R"({"a":1,"a":2})") && throwsOn(R"({"o":{"a":1,"a":2}})") && throwsOn("{") &&
              throwsOn(std::string(MaxJsonDepth + 2, '[') + std::string(MaxJsonDepth + 2, ']')),
          "strict parse refuses a repeated key, a broken document and excess depth");
    Check(!throwsOn(R"([{"a":1},{"a":2}])"), "the same key in two objects is no repeat");
    std::string const token = "synthetic-not-a-real-link-token";
    Check(BearerMatches("Bearer " + token, token), "exact bearer matches");
    Check(!BearerMatches("Bearer " + token + "x", token) && !BearerMatches("Bearer " + token.substr(1), token) &&
              !BearerMatches("bearer " + token, token) &&
              !BearerMatches("Bearer " + std::string(token.size(), 'x'), token) &&
              !BearerMatches("Bearer " + std::string(MaxBearerBytes + 1, 'x'), std::string(MaxBearerBytes + 1, 'x')),
          "another, long or miswritten bearer refused");
    Check(UsableText("Hello.\nAgain.", 16) && !UsableText(std::string("a\0b", 3), 16) && !UsableText(" \n\t", 16) &&
              !UsableText(std::string(17, 'x'), 16) && UsableText(std::string(16, 'x'), 16),
          "usable text: no NUL, not blank, at most max bytes");
    Check(!UsableName("Inn\nYard", 16) && UsableName("Inn Yard", 16), "a name holds no control character");
    Check(
        WireText("a\tb\x01", 16) == std::optional<std::string>("ab") && !WireText(" \x02", 16) && !WireText("\xff", 16),
        "wire text strips controls and refuses blank or invalid UTF-8");
}

struct TestSocket
{
    socket_t value = INVALID_SOCKET;
    ~TestSocket()
    {
        if (value != INVALID_SOCKET)
        {
            httplib::detail::shutdown_socket(value);
            httplib::detail::close_socket(value);
        }
    }
};

// Nonblocking I/O and a fixture deadline bound both teardown and failed-test
// cleanup. Only the thread owning an accepted socket closes it.
// The raw peer's thread must accept and send within the deadline, also on a busy PC. A call that does not end by the
// bound missed its deadline: the peer goes on until after it.
constexpr std::chrono::milliseconds RawDeadline{400};
constexpr std::chrono::milliseconds RawBound{1500};
constexpr std::chrono::milliseconds RawPeerLife{3000};

class RawPeer
{
public:
    enum class Mode
    {
        Continue,
        Headers,
        Body,
        NoRead
    };

    explicit RawPeer(Mode mode) : _mode(mode)
    {
        _listener.value = ::socket(AF_INET, SOCK_STREAM, 0);
        Check(_listener.value != INVALID_SOCKET, "raw peer socket");
        if (mode == Mode::NoRead)
            Check(httplib::detail::set_socket_opt(_listener.value, SOL_SOCKET, SO_RCVBUF, 1024),
                  "raw peer receive buffer");
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        Check(::bind(_listener.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
                  ::listen(_listener.value, 1) == 0,
              "raw peer loopback bind/listen");
        socklen_t size = sizeof(address);
        Check(::getsockname(_listener.value, reinterpret_cast<sockaddr*>(&address), &size) == 0,
              "raw peer ephemeral port");
        port = ntohs(address.sin_port);
        _thread = std::thread([this] { Run(); });
    }

    ~RawPeer() { Finish(); }

    void Finish()
    {
        _stop = true;
        if (_thread.joinable())
            _thread.join();
    }

    int port = 0;
    std::atomic<bool> accepted = false;
    std::atomic<std::size_t> sent = 0;

private:
    void Run()
    {
        auto const until = std::chrono::steady_clock::now() + RawPeerLife;
        while (!_stop && std::chrono::steady_clock::now() < until)
        {
            if (httplib::detail::select_read(_listener.value, 0, 10000) <= 0)
                continue;
            TestSocket peer{::accept(_listener.value, nullptr, nullptr)};
            if (peer.value == INVALID_SOCKET)
                return;
            accepted = true;
            httplib::detail::set_nonblocking(peer.value, true);
            std::string chunk;
            if (_mode == Mode::Continue)
                for (unsigned i = 0; i < 256; ++i)
                    chunk += "HTTP/1.1 100 Continue\r\n\r\n";
            else if (_mode == Mode::Headers)
                chunk = "HTTP/1.1 200 OK\r\nX-Synthetic: ";
            else if (_mode == Mode::Body)
                chunk = "HTTP/1.1 200 OK\r\nContent-Length: 20000\r\n\r\n";
            while (!_stop && std::chrono::steady_clock::now() < until)
            {
                if (_mode == Mode::NoRead)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    continue;
                }
                if (httplib::detail::select_write(peer.value, 0, 10000) <= 0)
                    continue;
                auto const bytes =
                    httplib::detail::send_socket(peer.value, chunk.data(), chunk.size(), CPPHTTPLIB_SEND_FLAGS);
                if (bytes <= 0)
                    return;
                sent += static_cast<std::size_t>(bytes);
                // Keep interim replies continuously readable. Drip other phases
                // so their independent header/body byte caps do not win first.
                if (_mode == Mode::Headers || _mode == Mode::Body)
                {
                    chunk = "x";
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
            }
            return;
        }
    }

    Mode const _mode;
    TestSocket _listener;
    std::atomic<bool> _stop = false;
    std::thread _thread;
};

void RawDeadlineChecks()
{
    auto settings = Settings();
    for (auto const mode : {RawPeer::Mode::Continue, RawPeer::Mode::Headers, RawPeer::Mode::Body})
    {
        RawPeer peer(mode);
        settings.endpoint = "http://127.0.0.1:" + std::to_string(peer.port);
        auto const started = std::chrono::steady_clock::now();
        auto const result = OllamaHttp_PostBridge(settings.endpoint, "echo", OllamaBridge::Headers(settings),
                                                   RawDeadline.count());
        auto const elapsed = std::chrono::steady_clock::now() - started;
        peer.Finish();
        Check(peer.accepted && peer.sent > 0, "raw deadline fixture exercised");
        Check(!result.ok() && result.body.empty() && result.error == "bridge_transport_timeout",
              "raw response timeout fails closed");
        Check(elapsed >= RawDeadline - std::chrono::milliseconds(20) && elapsed < RawBound,
              "absolute deadline during interim/header/body reads");
    }
}

void StalledWriteChecks()
{
    RawPeer peer(RawPeer::Mode::NoRead);
    auto const started = std::chrono::steady_clock::now();
    {
        BridgeDeadlineClient client("127.0.0.1", peer.port, started + RawDeadline);
        client.set_keep_alive(false);
        client.set_read_timeout(std::chrono::seconds(2));
        client.set_write_timeout(std::chrono::seconds(2));
        client.set_socket_options([](socket_t socket)
                                  { httplib::detail::set_socket_opt(socket, SOL_SOCKET, SO_SNDBUF, 1024); });
        // Fixture-only bulk data forces backpressure. Production still rejects
        // bodies above 64 KiB; no production socket option is changed for testing.
        std::string const body(4 * 1024 * 1024, 'x');
        std::size_t uploaded = 0;
        auto const response = client.Post("/v1/generate", body.data(), body.size(), "application/json",
                                          [&](uint64_t current, uint64_t)
                                          {
                                              uploaded = static_cast<std::size_t>(current);
                                              return true;
                                          });
        Check(!response && response.error() == httplib::Error::Write && uploaded < body.size(),
              "absolute deadline interrupts blocked write");
    }
    peer.Finish();
    Check(peer.accepted && std::chrono::steady_clock::now() - started < RawBound,
          "blocked write and owned socket/peer cleanup bounded");

    BridgeDeadlineClient expired("127.0.0.1", peer.port, std::chrono::steady_clock::now());
    Check(!expired.Post("/v1/generate", "{}", "application/json"), "expired connect refused");
}

// The server's stop joins the workers: a wait for an answer must not hold it until the deadline.
void StopChecks()
{
    auto settings = Settings();
    RawPeer peer(RawPeer::Mode::NoRead);
    settings.endpoint = "http://127.0.0.1:" + std::to_string(peer.port);
    OllamaHttpResult result;
    std::thread worker(
        [&] { result = OllamaHttp_PostBridge(settings.endpoint, "echo", OllamaBridge::Headers(settings), 30000); });
    auto const until = std::chrono::steady_clock::now() + RawBound;
    while (!peer.accepted && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    auto const stopped = std::chrono::steady_clock::now();
    g_OllamaHttpStop = true;
    worker.join();
    auto const elapsed = std::chrono::steady_clock::now() - stopped;
    g_OllamaHttpStop = false;
    peer.Finish();
    Check(peer.accepted && !result.ok() && result.error == "bridge_transport_unavailable",
          "stop: the wait for an answer fails");
    Check(elapsed < RawBound, "stop: a read wait ends at once");
}

void InterruptedConnectChecks()
{
    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;
    // Deterministic pending-connect equivalent: the real wait helper receives
    // an interrupted poll after 20 ms. No POSIX signal execution is claimed here.
    for (auto const budget : {80ms, 250ms})
    {
        auto const started = Clock::time_point{};
        auto now = started;
        unsigned waits = 0;
        auto interrupted = [&](pollfd* descriptor, nfds_t count, int timeout)
        {
            ++waits;
            Check(count == 1 && descriptor->events == (POLLIN | POLLOUT) && timeout == budget.count(),
                  "pending connect uses remaining deadline");
            now += 20ms;
#ifdef _WIN64
            WSASetLastError(WSAEINTR);
#else
            errno = EINTR;
#endif
            return waits == 1 ? -1 : 0;
        };
        auto const error = WaitForBridgeConnect(INVALID_SOCKET, started + budget, interrupted, [&] { return now; });
        Check(error == httplib::Error::Connection && waits == 1 && now == started + 20ms,
              "interrupted pending connect fails without renewing budget");
    }

    auto const expires = Clock::time_point{} + 80ms;
    auto now = expires - 20ms;
    unsigned waits = 0;
    auto lateReady = [&](pollfd* descriptor, nfds_t, int timeout)
    {
        ++waits;
        Check(timeout == 20, "pending connect deducts elapsed setup time");
        now += 20ms;
        descriptor->revents = POLLOUT;
        return 1;
    };
    Check(WaitForBridgeConnect(INVALID_SOCKET, expires, lateReady, [&] { return now; }) ==
                  httplib::Error::ConnectionTimeout &&
              waits == 1,
          "pending connect rejects readiness at absolute expiry");
    Check(WaitForBridgeConnect(INVALID_SOCKET, expires, lateReady, [&] { return now; }) ==
                  httplib::Error::ConnectionTimeout &&
              waits == 1,
          "expired pending connect does not poll");
}

void SignalSafetyChecks()
{
    unsigned calls = 0;
    bool succeeds = true;
    auto setOption = [&](socket_t socket, int level, int option, int value)
    {
        ++calls;
        Check(socket == INVALID_SOCKET && level == SOL_SOCKET && option == 123 && value == 1,
              "signal safety sets the supplied per-socket option");
        return succeeds;
    };
    Check(ConfigureBridgeSignalSafety(INVALID_SOCKET, true, 123, setOption) && calls == 0,
          "per-send protection needs no socket option");
    Check(ConfigureBridgeSignalSafety(INVALID_SOCKET, false, 123, setOption) && calls == 1,
          "per-socket protection requires successful setup");
    succeeds = false;
    Check(!ConfigureBridgeSignalSafety(INVALID_SOCKET, false, 123, setOption) && calls == 2,
          "failed per-socket protection fails closed");
    Check(!ConfigureBridgeSignalSafety(INVALID_SOCKET, false, 0, setOption) && calls == 2,
          "unsupported signal protection fails closed without a syscall");
}

#ifndef _WIN64
void ClosedPeerSignalChecks()
{
    // Fork before HttpChecks creates a Server (which globally ignores SIGPIPE).
    // Only the child resets/unblocks signals; the parent disposition is untouched.
    for (bool const protectedSend : {false, true})
    {
        pid_t const child = fork();
        Check(child >= 0, "isolated SIGPIPE child created");
        if (child == 0)
        {
            try
            {
                struct sigaction defaults{};
                defaults.sa_handler = SIG_DFL;
                Check(sigemptyset(&defaults.sa_mask) == 0 && sigaction(SIGPIPE, &defaults, nullptr) == 0 &&
                          sigaction(SIGALRM, &defaults, nullptr) == 0,
                      "child default signal dispositions");
                sigset_t unblocked;
                Check(sigemptyset(&unblocked) == 0 && sigaddset(&unblocked, SIGPIPE) == 0 &&
                          sigaddset(&unblocked, SIGALRM) == 0 && sigprocmask(SIG_UNBLOCK, &unblocked, nullptr) == 0,
                      "child signal masks");
                alarm(3);
                if (!protectedSend)
                {
                    int pair[2];
                    Check(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0, "negative-control socket pair");
                    TestSocket writer{pair[0]};
                    Check(::close(pair[1]) == 0, "negative-control closed peer");
                    ::send(writer.value, "x", 1, 0);
                    _exit(2);  // An unprotected closed-peer send must terminate this child with SIGPIPE.
                }

                TestSocket listener{::socket(AF_INET, SOCK_STREAM, 0)};
                sockaddr_in address{};
                address.sin_family = AF_INET;
                address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
                Check(listener.value != INVALID_SOCKET &&
                          ::bind(listener.value, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
                          ::listen(listener.value, 1) == 0,
                      "closed-peer listener ready");
                socklen_t length = sizeof(address);
                Check(::getsockname(listener.value, reinterpret_cast<sockaddr*>(&address), &length) == 0,
                      "closed-peer listener port");
                auto const expires = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
                socket_t owned = INVALID_SOCKET;
                {
                    BridgeDeadlineClient client("127.0.0.1", ntohs(address.sin_port), expires);
                    client.set_keep_alive(false);
                    client.set_header_writer(
                        [&](httplib::Stream&, httplib::Headers&) -> ssize_t
                        {
                            TestSocket peer{::accept(listener.value, nullptr, nullptr)};
                            Check(peer.value != INVALID_SOCKET, "closed-peer connection accepted");
                            Check(::close(peer.value) == 0, "peer closes before request write");
                            peer.value = INVALID_SOCKET;
                            owned = client.socket();
#ifdef SO_NOSIGPIPE
                            int enabled = 0;
                            socklen_t optionLength = sizeof(enabled);
                            Check(::getsockopt(owned, SOL_SOCKET, SO_NOSIGPIPE, &enabled, &optionLength) == 0 &&
                                      enabled == 1,
                                  "owned socket has per-socket SIGPIPE suppression");
#endif
                            // Force EPIPE on the next real stream send regardless of TCP close/RST timing.
                            Check(::shutdown(owned, SHUT_WR) == 0, "closed-peer write shutdown");
                            return 1;
                        });
                    auto const result = client.Post("/v1/generate", "{}", "application/json");
                    Check(!result && result.error() == httplib::Error::Write, "closed-peer send fails terminally");
                    Check(owned != INVALID_SOCKET && client.socket() == INVALID_SOCKET && fcntl(owned, F_GETFD) == -1 &&
                              errno == EBADF,
                          "failed send closes owned socket before client destruction");
                }
                Check(std::chrono::steady_clock::now() < expires, "closed-peer failure and cleanup bounded");
                struct sigaction after{};
                Check(sigaction(SIGPIPE, nullptr, &after) == 0 && after.sa_handler == SIG_DFL,
                      "transport preserves default SIGPIPE disposition");
                _exit(0);
            }
            catch (...)
            {
                _exit(1);
            }
        }
        int status = 0;
        pid_t waited;
        do
        {
            waited = waitpid(child, &status, 0);
        } while (waited < 0 && errno == EINTR);
        Check(waited == child, "isolated SIGPIPE child reaped");
        Check(
            protectedSend ? WIFEXITED(status) && WEXITSTATUS(status) == 0
                          : WIFSIGNALED(status) && WTERMSIG(status) == SIGPIPE,
            protectedSend ? "protected closed-peer send survives and cleans up" : "raw send SIGPIPE negative control");
    }
}
#endif

void HttpChecks()
{
    using namespace OllamaBridge;
    httplib::Server server;
    server.new_task_queue = [] { return new httplib::ThreadPool(2); };
    std::atomic<unsigned> received = 0;
    std::atomic<bool> sawHeader = false;
    server.Post("/v1/generate",
                [&](httplib::Request const& request, httplib::Response& response)
                {
                    ++received;
                    sawHeader = request.get_header_value("Authorization") == "Bearer " + Settings().token;
                    if (request.body == "oversize")
                        response.set_content(std::string(MaxResponseBytes + 1, 'x'), "application/json");
                    else if (request.body == "slow")
                    {
                        std::this_thread::sleep_for(std::chrono::milliseconds(250));
                        response.set_content("{}", "application/json");
                    }
                    else if (request.body == "redirect")
                        response.set_redirect("http://127.0.0.1:1/forbidden");
                    else
                        response.set_content("{\"synthetic\":true}", "application/json");
                });
    int const port = server.bind_to_any_port("127.0.0.1");
    Check(port > 0, "synthetic peer bind");
    std::thread listener([&] { server.listen_after_bind(); });
    struct StopPeer
    {
        httplib::Server& server;
        std::thread& listener;
        ~StopPeer()
        {
            server.stop();
            if (listener.joinable())
                listener.join();
        }
    } cleanup{server, listener};
    auto const readyDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!server.is_running() && std::chrono::steady_clock::now() < readyDeadline)
        std::this_thread::yield();
    Check(server.is_running(), "synthetic peer ready deadline");
    auto settings = Settings();
    settings.endpoint = "http://127.0.0.1:" + std::to_string(port);
    auto const headers = Headers(settings);
    auto result = OllamaHttp_PostBridge(settings.endpoint, "echo", headers, 1000);
    Check(result.ok() && result.error.empty() && result.body == "{\"synthetic\":true}" && sawHeader,
          "actual bounded HTTP/auth/path");
    result = OllamaHttp_PostBridge(settings.endpoint, "oversize", headers, 1000);
    Check(!result.ok() && result.body.empty() && result.error == "bridge_response_too_large", "stream response cap");
    result = OllamaHttp_PostBridge(settings.endpoint, "redirect", headers, 1000);
    Check(result.status == 302 && received == 3, "no redirect follow");
    auto const started = std::chrono::steady_clock::now();
    result = OllamaHttp_PostBridge(settings.endpoint, "slow", headers, 80);
    auto const elapsed = std::chrono::steady_clock::now() - started;
    Check(!result.ok() && result.body.empty() && result.error == "bridge_transport_timeout" &&
              elapsed < std::chrono::milliseconds(500),
          "actual stalled read deadline");
    Check(!OllamaHttp_PostBridge(settings.endpoint, "echo", {}, 1000).ok(), "missing HTTP token");
    Check(!OllamaHttp_PostBridge("http://localhost:" + std::to_string(port), "echo", headers, 1000).ok(),
          "nonliteral endpoint rejected before HTTP");
    Check(!OllamaHttp_PostBridge(settings.endpoint, std::string(MaxRequestBytes + 1, 'x'), headers, 1000).ok(),
          "request size rejected before HTTP");
    Check(!OllamaHttp_PostBridge(settings.endpoint, "echo", headers, 0).ok(), "expired transport no HTTP");
    server.stop();
    listener.join();
    auto const refusedAt = std::chrono::steady_clock::now();
    result = OllamaHttp_PostBridge(settings.endpoint, "echo", headers, 1000);
    Check(!result.ok() && result.body.empty() && std::chrono::steady_clock::now() - refusedAt < std::chrono::seconds(2),
          "actual quick refusal");
}

}  // namespace

int main()
{
    try
    {
        BoundaryChecks();
        GenerateChecks();
        JsonChecks();
        InterruptedConnectChecks();
        SignalSafetyChecks();
#ifndef _WIN64
        ClosedPeerSignalChecks();
#endif
        HttpChecks();
        RawDeadlineChecks();
        StalledWriteChecks();
        StopChecks();
        std::cout << "bridge-selftest: " << checks << " checks passed (synthetic, no live game authority/delivery)\n";
        return 0;
    }
    catch (std::exception const& error)
    {
        std::cerr << "bridge-selftest failed: " << error.what() << '\n';
        return 1;
    }
}
