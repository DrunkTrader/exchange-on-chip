// The relay server: sockets, timers and secrets. Browsers connect to one port, the chip to another.
// All decisions are in lobby.cpp and relay_session.cpp. One thread does everything, so no locks.
//
// usage: relay SECRETS_FOLDER [options], started in the folder that contains web/
//   --sim          run the chip's code inside this program instead of waiting for the real one
//   --load N       no visitors, send N random commands to the real chip and check the answers
//   --lan ADDRESS  also serve browsers on this address of this machine, for phones at home
//   --port N       the port for browsers, 8080 if not given
//   --chip-host A  wait for the chip on this address only. 127.0.0.1 when a proxy passes it on
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "exchange/chip_session.hpp"
#include "load_test.hpp"
#include "lobby.hpp"

#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <App.h>
#ifdef _WIN32
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif
#ifdef _MSC_VER
#pragma warning(pop)
#endif

using namespace exchange;

namespace {

// Browsers reach this port through a proxy on the same machine, which adds HTTPS.
constexpr std::string_view kLoopback = "127.0.0.1";
constexpr int kDefaultBrowserPort = 8080;
// The chip connects here directly, over TLS with this relay's own certificate.
constexpr int kChipPort = 8443;
// Without this, Windows lets a second relay share the port and take half of the visitors.
constexpr int kOnlyOne = LIBUS_LISTEN_EXCLUSIVE_PORT;
constexpr const char* kEveryone = "all";

using BrowserSocket = uWS::WebSocket<false, true, Lobby::Visitor>;
struct Nothing {};
using ChipSocket = uWS::WebSocket<true, true, Nothing>;

// The chip's own code, in this process. For working on the relay and the page without the board.
struct SimulatedChip {
    ChipSession session{std::random_device{}()};
    Exchange engine;
};

struct Options {
    std::string secrets;
    std::string lan;                    // empty: only this machine
    std::string chip_host{"0.0.0.0"};  // every address of this machine
    int port{kDefaultBrowserPort};
    std::uint32_t load{};
    bool simulate{};
};

// Everything the relay serves, read once at the start. A request can only name one of these, so
// there is no path from a request to any other file.
struct Page {
    const char* url;
    const char* file;
    const char* type;
    std::string body{};
};
std::vector<Page> read_pages() {
    std::vector<Page> pages{
        {"/", "web/index.html", "text/html; charset=utf-8"},
        {"/style.css", "web/style.css", "text/css; charset=utf-8"},
        {"/theme.js", "web/theme.js", "text/javascript; charset=utf-8"},
        {"/app.js", "web/app.js", "text/javascript; charset=utf-8"},
        {"/geist.woff2", "web/geist.woff2", "font/woff2"},
        {"/geist-mono.woff2", "web/geist-mono.woff2", "font/woff2"},
        {"/how-it-works", "docs/system-design.html", "text/html; charset=utf-8"},
    };
    for (Page& page : pages) {
        std::ifstream file(page.file, std::ios::binary);
        page.body.assign(std::istreambuf_iterator<char>(file), {});
        if (page.body.empty()) {
            std::fprintf(stderr, "FAIL: cannot read %s, start the relay in the project folder\n",
                         page.file);
            std::exit(1);
        }
    }
    return pages;
}

std::string first_line(const std::string& path) {
    std::ifstream file(path);
    std::string line;
    if (!std::getline(file, line) || line.size() < 32) {
        std::fprintf(stderr, "FAIL: %s needs a secret of at least 32 characters\n", path.c_str());
        std::exit(1);
    }
    return line;
}

// Takes the same time wherever the first difference is, so timing reveals nothing.
bool is_bearer(std::string_view header, std::string_view token) {
    constexpr std::string_view kPrefix = "Bearer ";
    if (header.size() != kPrefix.size() + token.size() || !header.starts_with(kPrefix)) return false;
    header.remove_prefix(kPrefix.size());
    unsigned difference = 0;
    for (std::size_t i = 0; i < token.size(); ++i) {
        difference |= static_cast<unsigned char>(header[i]) ^ static_cast<unsigned char>(token[i]);
    }
    return difference == 0;
}

// The part of an address that the limits count. One IPv6 customer gets at least 2^64 addresses that
// differ only in the second half, so that half is cut off.
std::string limit_key(const std::string& address) {
    unsigned char bytes[16];
    if (inet_pton(AF_INET6, address.c_str(), bytes) != 1) return address;
    static constexpr unsigned char kIpv4Inside[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
    if (std::memcmp(bytes, kIpv4Inside, sizeof kIpv4Inside) == 0) return address;
    return "v6 " + std::string(reinterpret_cast<const char*>(bytes), 8);
}

// Only the proxy on this machine may say who the visitor is. Everybody else is who they are, or a
// phone in the same network could invent a new address for every message.
std::string visitor_address(std::string_view peer, std::string_view forwarded) {
    if (peer != kLoopback || forwarded.empty()) return limit_key(std::string(peer));
    forwarded = forwarded.substr(forwarded.rfind(',') + 1);
    while (forwarded.starts_with(' ')) forwarded.remove_prefix(1);
    return limit_key(std::string(forwarded));
}

class Server {
public:
    explicit Server(const Options& options)
        : options_{options},
          chip_token_{first_line(options.secrets + "/chip_token")},
          admin_token_{first_line(options.secrets + "/admin_token")},
          key_{options.secrets + "/key.pem"},
          certificate_{options.secrets + "/cert.pem"},
          pages_{read_pages()},
          load_{options.load ? std::make_unique<LoadTest>(options.load) : nullptr},
          simulated_{options.simulate ? std::make_unique<SimulatedChip>() : nullptr},
          chip_app_{uWS::SocketContextOptions{.key_file_name = key_.c_str(),
                                              .cert_file_name = certificate_.c_str()}},
          lobby_{[this](std::string_view text) {
                     browser_app_.publish(kEveryone, text, uWS::OpCode::TEXT);
                 },
                 options.simulate} {
        serve_browsers();
        if (simulated_) {
            simulated_->session.connected();
            chip().connected();
        } else {
            serve_chip();
        }
        every(100, [](Server& server) { server.lobby_.publish(); });
        every(1000, [](Server& server) { server.lobby_.every_second(); });
    }

    void run() { browser_app_.run(); }  // both apps share this thread's event loop

private:
    RelaySession& chip() { return load_ ? load_->session() : lobby_.chip(); }

    void serve_browsers() {
        browser_app_.ws<Lobby::Visitor>(
            "/ws",
            {.maxPayloadLength = 512,
             .idleTimeout = 60,
             // A browser that cannot keep up is disconnected, so it never holds up the others.
             .maxBackpressure = 256 * 1024,
             .closeOnBackpressureLimit = true,
             .upgrade =
                 [](auto* response, auto* request, auto* context) {
                     response->template upgrade<Lobby::Visitor>(
                         {.address = visitor_address(response->getRemoteAddressAsText(),
                                                     request->getHeader("x-forwarded-for"))},
                         request->getHeader("sec-websocket-key"),
                         request->getHeader("sec-websocket-protocol"),
                         request->getHeader("sec-websocket-extensions"), context);
                 },
             .open =
                 [this](BrowserSocket* socket) {
                     Lobby::Visitor& visitor = *socket->getUserData();
                     visitor.send = [socket](std::string_view text) {
                         socket->send(text, uWS::OpCode::TEXT);
                     };
                     visitor.close = [socket](int code) { socket->end(code); };
                     socket->subscribe(kEveryone);
                     lobby_.joined(visitor);
                 },
             .message =
                 [this](BrowserSocket* socket, std::string_view text, uWS::OpCode) {
                     lobby_.message(*socket->getUserData(), text);
                     flush();
                 },
             .close =
                 [this](BrowserSocket* socket, int, std::string_view) {
                     lobby_.left(*socket->getUserData());
                 }});
        browser_app_.post("/admin/:action", [this](auto* response, auto* request) {
            // Only from this machine itself, not through the proxy and not from the home network.
            const bool here = response->getRemoteAddressAsText() == kLoopback &&
                              request->getHeader("x-forwarded-for").empty();
            if (!here || !is_bearer(request->getHeader("authorization"), admin_token_)) {
                response->writeStatus("401 Unauthorized")->end("not allowed\n");
                return;
            }
            const std::string_view action = request->getParameter(0);
            bool done = true;
            if (action == "pause") lobby_.set_paused(true);
            else if (action == "resume") lobby_.set_paused(false);
            else if (action == "reset") done = lobby_.new_season();
            else done = false;
            flush();
            response->writeStatus(done ? "200 OK" : "409 Conflict")->end(done ? "ok\n" : "refused\n");
        });
        for (const Page& page : pages_) {
            browser_app_.get(page.url, [&page](auto* response, auto*) {
                response->writeHeader("Content-Type", page.type)
                    ->writeHeader("Cache-Control", "no-cache")
                    ->writeHeader("X-Content-Type-Options", "nosniff")
                    ->writeHeader("Referrer-Policy", "no-referrer")
                    // What a page may load stands in the page itself. This part only works here.
                    ->writeHeader("Content-Security-Policy", "frame-ancestors 'none'")
                    ->end(page.body);
            });
        }
        browser_app_.any("/*", [](auto* response, auto*) {
            response->writeStatus("404 Not Found")->end("not found\n");
        });
        for (const std::string& host : {std::string(kLoopback), options_.lan}) {
            if (host.empty()) continue;
            browser_app_.listen(host, options_.port, kOnlyOne, [&host, this](auto* socket) {
                listening(socket, "browsers on " + host, options_.port);
            });
        }
    }

    void serve_chip() {
        chip_app_.ws<Nothing>(
            "/chip",
            {.maxPayloadLength = kMaxFrame,
             // The chip reports every second, so silence means the connection is dead.
             .idleTimeout = 8,
             .upgrade =
                 [this](auto* response, auto* request, auto* context) {
                     if (!is_bearer(request->getHeader("authorization"), chip_token_)) {
                         std::printf("refused a chip with a wrong token\n");
                         response->writeStatus("401 Unauthorized")->end();
                         return;
                     }
                     response->template upgrade<Nothing>(
                         {}, request->getHeader("sec-websocket-key"),
                         request->getHeader("sec-websocket-protocol"),
                         request->getHeader("sec-websocket-extensions"), context);
                 },
             .open =
                 [this](ChipSocket* socket) {
                     // Only one chip. A new connection replaces the old one, because after a lost
                     // Wi-Fi link the old one can look alive here for seconds.
                     if (ChipSocket* old = std::exchange(chip_socket_, socket)) old->end(1001);
                     std::printf("chip connected\n");
                     chip().connected();
                 },
             .message =
                 [this](ChipSocket* socket, std::string_view bytes, uWS::OpCode) {
                     if (socket != chip_socket_) return;
                     const bool was_ready = chip().ready();
                     const auto* data = reinterpret_cast<const std::uint8_t*>(bytes.data());
                     if (!chip().receive({data, bytes.size()})) {
                         std::printf("the chip broke the protocol, closing\n");
                         socket->end(1002);
                         return;
                     }
                     if (!was_ready && chip().ready()) lobby_.chip_changed();
                     flush();
                 },
             .close =
                 [this](ChipSocket* socket, int code, std::string_view) {
                     if (socket != chip_socket_) return;
                     std::printf("chip disconnected, code %d\n", code);
                     chip_socket_ = nullptr;
                     chip().disconnected();
                     lobby_.chip_changed();
                 }});
        chip_app_.listen(options_.chip_host, kChipPort, kOnlyOne, [this](auto* socket) {
            listening(socket, "the chip on " + options_.chip_host, kChipPort);
        });
    }

    static void listening(us_listen_socket_t* socket, const std::string& who, int port) {
        if (!socket) {
            std::fprintf(stderr, "FAIL: cannot listen for %s on port %d\n", who.c_str(), port);
            std::exit(1);
        }
        std::printf("listening for %s on port %d\n", who.c_str(), port);
    }

    // Sends what waits for the chip. Called after everything that may have queued a command.
    void flush() {
        if (load_) load_->fill();
        std::array<std::uint8_t, kMaxFrame> buffer;
        if (simulated_) return flush_simulated(buffer);
        while (chip_socket_) {
            const auto frame = chip().next_frame(buffer);
            if (frame.empty()) break;
            chip_socket_->send({reinterpret_cast<const char*>(frame.data()), frame.size()});
        }
    }

    // Passes frames back and forth until neither side has anything left to say.
    void flush_simulated(std::array<std::uint8_t, kMaxFrame>& buffer) {
        ChipSession& board = simulated_->session;
        const bool was_ready = chip().ready();
        for (bool busy = true; busy;) {
            busy = false;
            while (board.process_next([this](const Command& c) { return simulated_->engine.apply(c); })) {
            }
            if (const auto frame = board.next_frame(buffer); !frame.empty()) {
                busy = chip().receive(frame);
            }
            if (const auto frame = chip().next_frame(buffer); !frame.empty()) {
                busy = board.receive(frame) || busy;
            }
        }
        if (!was_ready && chip().ready()) lobby_.chip_changed();
    }

    // Calls action(*this) again and again, then sends what it queued for the chip.
    using Action = void (*)(Server&);
    struct Timer {
        Server* server;
        Action action;
    };
    void every(int milliseconds, Action action) {
        auto* loop = reinterpret_cast<us_loop_t*>(uWS::Loop::get());
        us_timer_t* timer = us_create_timer(loop, 0, sizeof(Timer));
        const Timer data{this, action};
        std::memcpy(us_timer_ext(timer), &data, sizeof data);
        us_timer_set(
            timer,
            [](us_timer_t* fired) {
                Timer due;
                std::memcpy(&due, us_timer_ext(fired), sizeof due);
                due.action(*due.server);
                due.server->flush();
            },
            milliseconds, milliseconds);
    }

    Options options_;
    std::string chip_token_;
    std::string admin_token_;
    std::string key_;
    std::string certificate_;
    std::vector<Page> pages_;
    std::unique_ptr<LoadTest> load_;
    std::unique_ptr<SimulatedChip> simulated_;
    uWS::App browser_app_;
    uWS::SSLApp chip_app_;
    ChipSocket* chip_socket_{};
    Lobby lobby_;
};

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // so a log file is never behind
    Options options;
    bool understood = argc > 1;
    if (understood) options.secrets = argv[1];
    for (int i = 2; i < argc; ++i) {
        const std::string_view name = argv[i];
        const char* value = i + 1 < argc ? argv[i + 1] : nullptr;
        if (name == "--sim") {
            options.simulate = true;
        } else if (name == "--load" && value) {
            options.load = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (name == "--lan" && value) {
            options.lan = argv[++i];
        } else if (name == "--port" && value) {
            options.port = std::atoi(argv[++i]);
        } else if (name == "--chip-host" && value) {
            options.chip_host = argv[++i];
        } else {
            understood = false;
        }
    }
    if (!understood || (options.simulate && options.load)) {
        std::fprintf(stderr, "usage: relay SECRETS_FOLDER [--sim | --load N] [--lan ADDRESS] [--port N] "
                             "[--chip-host ADDRESS]\n");
        return 1;
    }
    std::make_unique<Server>(options)->run();
}
