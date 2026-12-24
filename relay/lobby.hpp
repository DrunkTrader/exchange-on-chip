// Everything the relay decides itself: who a visitor is, which account they hold, how fast they may
// trade, and what each browser is told. Knows nothing about sockets, only about sending text.
#pragma once

#include <array>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "bots.hpp"
#include "mirror.hpp"
#include "relay_session.hpp"
#include "token_bucket.hpp"

namespace exchange {

class Lobby : private RelaySessionListener {
public:
    using Clock = TokenBucket::Clock;
    using Json = nlohmann::json;

    // One browser connection. send and close must stay valid until left() is called.
    struct Visitor {
        std::string address;  // for the limits per address
        std::function<void(std::string_view)> send{};
        std::function<void(int code)> close{};
        struct Session* session{};
    };
    // Why the relay closed a connection. The page must not reconnect by itself after either one.
    static constexpr int kReplaced = 4001;  // the same visitor opened another page
    static constexpr int kTooMany = 4002;   // too many pages or too fast from one address

    using Broadcast = std::function<void(std::string_view)>;

    // broadcast reaches every open browser. simulated only labels the chip panel.
    Lobby(Broadcast broadcast, bool simulated);
    ~Lobby();

    RelaySession& chip() { return chip_; }

    void joined(Visitor& visitor);  // sends the state of the market
    void left(Visitor& visitor);
    void message(Visitor& visitor, std::string_view text);

    void publish();      // call 10 times a second: price levels and balances that changed
    void every_second();
    void chip_changed(); // the chip connected or went away

    void set_paused(bool paused);
    bool new_season();   // false when the chip cannot take the command now

private:
    void on_new_boot() override;
    void on_event(const EventRecord& record) override;
    void on_stats(const Stats& stats) override;

    void hello(Visitor& visitor, const Json& request);
    void order(Session& session, const Json& request);
    void cancel(Session& session, const Json& request);
    void submit(Session& session, const Json& request, const Command& command);
    void refuse(Session& session, const Json& request, std::string_view why);

    std::string unused_name();
    void give_account(Session& session);
    void open_waiting_accounts();
    bool take_account_back(Session& session);  // false when the chip cannot do it now
    bool forget_somebody_from(const std::string& address);
    void remove(Session& session);
    void send_account(const Session& session);
    void tell_fill(AccountId id, OrderId order, const Event& trade, bool bought, bool waiting);
    void send_leaders();

    std::string name_of(AccountId id) const;
    Json status() const;
    Json book() const;

    Broadcast broadcast_;
    bool simulated_;
    RelaySession chip_{*this};
    Mirror mirror_;
    Bots bots_;
    std::random_device random_;

    std::unordered_map<std::string, std::unique_ptr<Session>> sessions_;  // by secret token
    std::array<Session*, kMaxAccounts> holder_{};
    std::vector<AccountId> free_accounts_;
    std::deque<AccountId> to_open_;  // accounts that still need an OpenAccount command

    struct Address {
        TokenBucket bucket;
        int visitors{};
        int sessions{};
    };
    std::map<std::string, Address> addresses_;
    TokenBucket global_;

    // Who to tell about the answer to a command.
    struct Origin {
        std::string token;
        Json request_id;
        bool limit;
    };
    std::unordered_map<std::uint32_t, Origin> origins_;

    std::array<std::array<std::uint32_t, kMaxPrice + 1>, 2> published_{};
    std::vector<AccountId> changed_accounts_;
    Json new_trades_ = Json::array();
    Json recent_trades_ = Json::array();
    bool between_commands_{true};  // the mirror is complete only then
    bool paused_{};
    int seasons_{};
    int crashes_{};
    bool met_chip_{};
};

}  // namespace exchange
