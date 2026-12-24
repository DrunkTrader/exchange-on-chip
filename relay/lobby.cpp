#include "lobby.hpp"

#include <algorithm>
#include <utility>

namespace exchange {
namespace {

using Clock = Lobby::Clock;
using Json = Lobby::Json;

// Orders and cancels per visitor.
constexpr double kSessionRate = 5, kSessionBurst = 10;
// Messages of any kind per address, which several people may share.
constexpr double kAddressRate = 20, kAddressBurst = 60;
constexpr int kVisitorsPerAddress = 10;
constexpr int kSessionsPerAddress = 10;  // also stops one address from taking every account
// Orders and cancels from all visitors together. About a fifth of the measured 1,076 a second, so
// bots, new accounts and a slower network still fit.
constexpr double kGlobalRate = 200, kGlobalBurst = 200;
// Visitors get 500 accounts with 8 waiting orders each. That is 4,000 of the chip's 4,096 order
// slots, so visitors together can never fill the book and lock everybody else out.
constexpr AccountId kVisitorAccounts = 500;
constexpr std::size_t kWaitingOrders = 8;
static_assert(kVisitorAccounts * kWaitingOrders + 64 <= kMaxOrders);
constexpr AccountId kLastAccount = kBotAccounts + kVisitorAccounts - 1;
constexpr auto kIdleLimit = std::chrono::minutes(30);
constexpr std::size_t kRecentTrades = 50;
constexpr std::size_t kLeaders = 10;
constexpr Price kPriceBeforeTrades = 100;

constexpr const char* kAdjectives[] = {
    "brave", "calm",  "clever", "eager", "fuzzy", "gentle", "happy", "jolly", "kind",  "lively",
    "lucky", "merry", "nimble", "proud", "quick", "quiet",  "sharp", "shy",   "silly", "sleepy",
    "smart", "sunny", "swift",  "witty"};
constexpr const char* kAnimals[] = {
    "badger", "beaver", "bison",  "crane", "dolphin", "eagle", "falcon", "ferret", "fox",  "gecko",
    "heron",  "ibex",   "jackal", "koala", "lemur",   "lynx",  "moose",  "newt",   "otter", "owl",
    "panda",  "puffin", "raven",  "seal"};

const char* text_of(Side side) { return side == Side::Buy ? "buy" : "sell"; }

const char* text_of(Reason reason) {
    switch (reason) {
        case Reason::None: break;
        case Reason::UnknownAccount: return "unknown account";
        case Reason::BadQuantity: return "bad quantity";
        case Reason::BadPrice: return "bad price";
        case Reason::NoLiquidity: return "nobody to trade with";
        case Reason::TooManyOpenOrders: return "too many open orders";
        case Reason::BookFull: return "book is full";
        case Reason::InsufficientCash: return "not enough cash";
        case Reason::InsufficientShares: return "not enough shares";
        case Reason::AccountInUse: return "account in use";
        case Reason::UnknownOrder: return "unknown order";
        case Reason::NotOwner: return "not your order";
        case Reason::Requested: return "requested";
        case Reason::IocRemainder: return "nobody left within the price limit";
        case Reason::SelfTrade: return "met your own order";
        case Reason::FillLimit: return "too many fills";
        case Reason::AccountClosing: return "account closed";
    }
    return "none";
}

// The next two never throw and never trust the type of a field.
std::string_view text(const Json& request, const char* key) {
    const auto field = request.find(key);
    if (field == request.end() || !field->is_string()) return {};
    return field->get_ref<const std::string&>();
}

std::optional<std::int64_t> integer(const Json& request, const char* key, std::int64_t min,
                                    std::int64_t max) {
    const auto field = request.find(key);
    if (field == request.end() || !field->is_number_integer()) return std::nullopt;
    if (field->is_number_unsigned() && field->get<std::uint64_t>() > std::uint64_t(max)) {
        return std::nullopt;
    }
    const auto value = field->get<std::int64_t>();
    if (value < min || value > max) return std::nullopt;
    return value;
}

}  // namespace

// One visitor, who may be away. Found again by the secret token their browser keeps.
struct Session {
    std::string token;
    std::string name;
    std::string address;
    std::optional<AccountId> account;  // empty for a spectator
    Lobby::Visitor* visitor{};         // empty while no browser is open
    TokenBucket bucket{kSessionRate, kSessionBurst};
    std::size_t limits_unanswered{};  // limit orders the chip has not answered yet
    Clock::time_point last_active{Clock::now()};

    void tell(const Json& message) const {
        if (visitor) visitor->send(message.dump());
    }
};

Lobby::Lobby(Broadcast broadcast, bool simulated)
    : broadcast_{std::move(broadcast)}, simulated_{simulated}, global_{kGlobalRate, kGlobalBurst} {
    for (AccountId id = kLastAccount; id >= kBotAccounts; --id) free_accounts_.push_back(id);
}

Lobby::~Lobby() = default;

// ---------------------------------------------------------------------------------------------
// Visitors
// ---------------------------------------------------------------------------------------------

void Lobby::joined(Visitor& visitor) {
    Address& address = addresses_.try_emplace(visitor.address,
                                              TokenBucket{kAddressRate, kAddressBurst})
                           .first->second;
    if (++address.visitors > kVisitorsPerAddress || !address.bucket.take(Clock::now())) {
        return visitor.close(kTooMany);
    }
    visitor.send(status().dump());
    visitor.send(book().dump());
    visitor.send(Json{{"type", "trades"}, {"trades", recent_trades_}}.dump());
}

void Lobby::left(Visitor& visitor) {
    --addresses_.at(visitor.address).visitors;
    if (Session* session = std::exchange(visitor.session, nullptr)) {
        session->visitor = nullptr;
        if (!session->account) remove(*session);
    }
}

void Lobby::message(Visitor& visitor, std::string_view text_message) {
    if (!addresses_.at(visitor.address).bucket.take(Clock::now())) {
        return visitor.send(R"({"type":"error","error":"too many messages"})");
    }
    const Json request = Json::parse(text_message, nullptr, false);
    const std::string_view type = request.is_object() ? text(request, "type") : "";
    if (type == "hello" && !visitor.session) return hello(visitor, request);
    if (visitor.session) {
        visitor.session->last_active = Clock::now();
        if (type == "order") return order(*visitor.session, request);
        if (type == "cancel") return cancel(*visitor.session, request);
    }
    visitor.send(R"({"type":"error","error":"bad message"})");
}

void Lobby::hello(Visitor& visitor, const Json& request) {
    const auto known = sessions_.find(std::string(text(request, "token")));
    Session* session = nullptr;
    if (known != sessions_.end()) {
        session = known->second.get();
        // The same visitor in a second tab. The newest one wins.
        if (Visitor* old = std::exchange(session->visitor, nullptr)) {
            old->session = nullptr;
            old->close(kReplaced);
        }
    } else {
        Address& address = addresses_.at(visitor.address);
        if (address.sessions >= kSessionsPerAddress && !forget_somebody_from(visitor.address)) {
            return visitor.send(R"({"type":"error","error":"too many visitors from this address"})");
        }
        ++address.sessions;
        auto created = std::make_unique<Session>();
        session = created.get();
        for (int i = 0; i < 4; ++i) {  // 128 random bits from the operating system
            char part[9];
            std::snprintf(part, sizeof part, "%08x", static_cast<unsigned>(random_()));
            session->token += part;
        }
        session->name = unused_name();
        session->address = visitor.address;
        sessions_.emplace(session->token, std::move(created));
    }
    session->visitor = &visitor;
    session->last_active = Clock::now();
    visitor.session = session;
    if (!session->account) give_account(*session);
    session->tell({{"type", "welcome"},
                   {"token", session->token},
                   {"name", session->name},
                   {"spectator", !session->account.has_value()}});
    if (session->account && mirror_.account(*session->account).open) send_account(*session);
}

// Trades name people only by this, so two visitors must never share one.
std::string Lobby::unused_name() {
    for (;;) {
        std::string name = std::string(kAdjectives[random_() % std::size(kAdjectives)]) + "-" +
                           kAnimals[random_() % std::size(kAnimals)] + "-" +
                           std::to_string(10 + random_() % 90);
        const auto taken = [&name](const auto& entry) { return entry.second->name == name; };
        if (std::ranges::none_of(sessions_, taken)) return name;
    }
}

void Lobby::order(Session& session, const Json& request) {
    const std::string_view side = text(request, "side");
    const std::string_view kind = text(request, "kind");
    const bool market = kind == "market";
    const auto quantity = integer(request, "quantity", 1, kMaxQuantity);
    const auto price = market ? 0 : integer(request, "price", kMinPrice, kMaxPrice);
    if ((side != "buy" && side != "sell") || (!market && kind != "limit" && kind != "ioc") ||
        !quantity || !price) {
        return refuse(session, request, "bad order");
    }
    submit(session, request,
           {.type = CommandType::NewOrder,
            .side = side == "buy" ? Side::Buy : Side::Sell,
            .order_type = market          ? OrderType::Market
                          : kind == "ioc" ? OrderType::Ioc
                                          : OrderType::Limit,
            .price = static_cast<Price>(*price),
            .quantity = static_cast<Quantity>(*quantity)});
}

void Lobby::cancel(Session& session, const Json& request) {
    const auto order = integer(request, "order", 1, 0xFFFFFFFF);
    if (!order) return refuse(session, request, "bad order");
    submit(session, request,
           {.type = CommandType::Cancel, .order = static_cast<OrderId>(*order)});
}

void Lobby::submit(Session& session, const Json& request, const Command& command) {
    if (!session.account) return refuse(session, request, "spectators cannot trade");
    if (!chip_.ready()) return refuse(session, request, "chip is offline");
    if (paused_) return refuse(session, request, "trading is paused");
    const bool limit =
        command.type == CommandType::NewOrder && command.order_type == OrderType::Limit;
    if (limit && mirror_.orders_of(*session.account).size() + session.limits_unanswered >=
                     kWaitingOrders) {
        return refuse(session, request, "too many open orders");
    }
    const Clock::time_point now = Clock::now();
    if (!session.bucket.take(now)) return refuse(session, request, "too fast");
    if (!global_.take(now)) return refuse(session, request, "busy");

    Command with_account = command;
    with_account.account = *session.account;
    const auto number = chip_.send(with_account);
    if (!number) return refuse(session, request, "busy");
    const auto id = integer(request, "id", 0, 0x7FFFFFFF);
    origins_.emplace(*number, Origin{session.token, id ? Json(*id) : Json(), limit});
    if (limit) ++session.limits_unanswered;
}

void Lobby::refuse(Session& session, const Json& request, std::string_view why) {
    const auto id = integer(request, "id", 0, 0x7FFFFFFF);
    session.tell(
        {{"type", "result"}, {"id", id ? Json(*id) : Json()}, {"ok", false}, {"reason", why}});
}

// ---------------------------------------------------------------------------------------------
// Accounts
// ---------------------------------------------------------------------------------------------

void Lobby::give_account(Session& session) {
    if (free_accounts_.empty()) return;
    session.account = free_accounts_.back();
    free_accounts_.pop_back();
    holder_[*session.account] = &session;
    to_open_.push_back(*session.account);
    open_waiting_accounts();
}

void Lobby::open_waiting_accounts() {
    while (!to_open_.empty() &&
           chip_.send({.type = CommandType::OpenAccount, .account = to_open_.front()})) {
        to_open_.pop_front();
    }
}

bool Lobby::take_account_back(Session& session) {
    const AccountId id = *session.account;
    if (!mirror_.account(id).open ||
        !chip_.send({.type = CommandType::CloseAccount, .account = id})) {
        return false;
    }
    holder_[id] = nullptr;
    session.account.reset();
    session.tell({{"type", "idle"}});
    if (!session.visitor) remove(session);
    return true;
}

// Makes room for a new visitor from a busy address, such as an office: the one who has been away
// longest gives up their account. False when all of them are still here.
bool Lobby::forget_somebody_from(const std::string& address) {
    Session* longest = nullptr;
    for (const auto& [token, session] : sessions_) {
        if (session->address != address || session->visitor || !session->account) continue;
        if (!longest || session->last_active < longest->last_active) longest = session.get();
    }
    return longest && take_account_back(*longest);
}

void Lobby::remove(Session& session) {
    --addresses_.at(session.address).sessions;
    sessions_.erase(session.token);
}

// ---------------------------------------------------------------------------------------------
// From the chip
// ---------------------------------------------------------------------------------------------

void Lobby::on_new_boot() {
    if (met_chip_) ++crashes_;
    met_chip_ = true;
    for (const auto& [number, origin] : origins_) {  // these commands died with the chip
        const auto session = sessions_.find(origin.token);
        if (session == sessions_.end()) continue;
        session->second->limits_unanswered = 0;
        session->second->tell({{"type", "result"},
                               {"id", origin.request_id},
                               {"ok", false},
                               {"reason", "chip restarted"}});
    }
    origins_.clear();
    new_trades_.clear();
    between_commands_ = true;
}

void Lobby::on_event(const EventRecord& record) {
    const Event& event = record.event;
    mirror_.apply(event);
    between_commands_ = record.last;

    switch (event.type) {
        case EventType::Reset:
            ++seasons_;
            recent_trades_.clear();
            free_accounts_.clear();
            to_open_.clear();
            for (AccountId id = 0; id < kBotAccounts; ++id) to_open_.push_back(id);
            for (AccountId id = kLastAccount; id >= kBotAccounts; --id) {
                if (holder_[id]) to_open_.push_back(id);
                else free_accounts_.push_back(id);
            }
            broadcast_(status().dump());
            break;
        case EventType::AccountClosed: free_accounts_.push_back(event.account); break;
        case EventType::Trade: {
            const bool buys = event.side == Side::Buy;
            new_trades_.push_back({{"price", event.price},
                                   {"quantity", event.quantity},
                                   {"side", text_of(event.side)},
                                   {"buyer", name_of(buys ? event.account : event.counterparty)},
                                   {"seller", name_of(buys ? event.counterparty : event.account)}});
            changed_accounts_.push_back(event.counterparty);
            tell_fill(event.account, event.order, event, buys, false);
            tell_fill(event.counterparty, event.resting_order, event, !buys, true);
            break;
        }
        default: break;
    }
    changed_accounts_.push_back(event.account);

    if (event.type == EventType::Cancelled && event.reason != Reason::Requested) {
        if (const Session* session = holder_[event.account]) {
            session->tell({{"type", "cancelled"},
                           {"order", event.order},
                           {"quantity", event.quantity},
                           {"reason", text_of(event.reason)}});
        }
    }
    const auto origin = origins_.find(record.command);
    if (origin != origins_.end()) {
        const bool rejected = event.type == EventType::Rejected;
        const auto session = sessions_.find(origin->second.token);
        // The first event of a command says whether it worked.
        if (session != sessions_.end()) {
            if (origin->second.limit) --session->second->limits_unanswered;
            Json result{{"type", "result"}, {"id", origin->second.request_id}, {"ok", !rejected}};
            if (rejected) result["reason"] = text_of(event.reason);
            else result["order"] = event.order;
            session->second->tell(result);
        }
        origins_.erase(origin);
    }
    if (!record.last) return;

    if (!new_trades_.empty()) {
        broadcast_(Json{{"type", "trades"}, {"trades", new_trades_}}.dump());
        for (Json& trade : new_trades_) recent_trades_.push_back(std::move(trade));
        new_trades_.clear();
        if (recent_trades_.size() > kRecentTrades) {
            recent_trades_.erase(recent_trades_.begin(),
                                 recent_trades_.end() - static_cast<int>(kRecentTrades));
        }
    }
    open_waiting_accounts();
}

// Tells one side of a trade about their own order. The public trades name no orders.
void Lobby::tell_fill(AccountId id, OrderId order, const Event& trade, bool bought, bool waiting) {
    if (!holder_[id]) return;
    holder_[id]->tell({{"type", "fill"},
                       {"order", order},
                       {"side", bought ? "buy" : "sell"},
                       {"price", trade.price},
                       {"quantity", trade.quantity},
                       {"waiting", waiting},
                       {"with", name_of(waiting ? trade.account : trade.counterparty)}});
}

void Lobby::on_stats(const Stats& stats) {
    broadcast_(Json{{"type", "chip"},
                    {"uptime_s", stats.uptime_s},
                    {"commands", stats.commands},
                    {"trades", stats.trades},
                    {"open_orders", stats.open_orders},
                    {"free_ram", stats.free_ram},
                    {"min_free_ram", stats.min_free_ram},
                    {"celsius", stats.temperature_tenths / 10.0},
                    {"signal_dbm", stats.signal_dbm},
                    {"command_queue_peak", stats.command_queue_peak},
                    {"event_queue_peak", stats.event_queue_peak},
                    {"p50_ns", stats.p50_ns},
                    {"p99_ns", stats.p99_ns},
                    {"p999_ns", stats.p999_ns},
                    {"max_ns", stats.max_ns}}
                   .dump());
}

void Lobby::chip_changed() {
    open_waiting_accounts();
    broadcast_(status().dump());
}

// ---------------------------------------------------------------------------------------------
// To the browsers
// ---------------------------------------------------------------------------------------------

void Lobby::publish() {
    if (!between_commands_) return;
    Json changes = Json::array();
    for (const Side side : {Side::Buy, Side::Sell}) {
        auto& published = published_[static_cast<std::size_t>(side)];
        for (Price price = kMinPrice; price <= kMaxPrice; ++price) {
            const std::uint32_t quantity = mirror_.level(side, price);
            if (published[price] == quantity) continue;
            published[price] = quantity;
            changes.push_back({text_of(side), price, quantity});
        }
    }
    if (!changes.empty()) broadcast_(Json{{"type", "levels"}, {"levels", changes}}.dump());

    std::ranges::sort(changed_accounts_);
    const auto repeated = std::ranges::unique(changed_accounts_);
    changed_accounts_.erase(repeated.begin(), repeated.end());
    for (const AccountId id : changed_accounts_) {
        if (holder_[id] && mirror_.account(id).open) send_account(*holder_[id]);
    }
    changed_accounts_.clear();
}

void Lobby::every_second() {
    if (chip_.ready() && !paused_ && between_commands_) {
        bots_.tick(mirror_, [this](const Command& command) { return chip_.send(command).has_value(); });
    }
    const Clock::time_point now = Clock::now();
    for (auto next = sessions_.begin(); next != sessions_.end();) {
        Session& session = *(next++)->second;  // remove() may erase it
        if (!session.account || now - session.last_active < kIdleLimit) continue;
        take_account_back(session);  // if not now, then next second
    }
    std::erase_if(addresses_, [now](auto& entry) {
        Address& address = entry.second;
        return address.visitors == 0 && address.sessions == 0 && address.bucket.full(now);
    });
    send_leaders();
}

void Lobby::send_account(const Session& session) {
    const Account& account = mirror_.account(*session.account);
    Json orders = Json::array();
    for (const OrderId id : mirror_.orders_of(*session.account)) {
        const Mirror::Order& order = mirror_.order(id);
        orders.push_back({{"order", id},
                          {"side", text_of(order.side)},
                          {"price", order.price},
                          {"remaining", order.remaining}});
    }
    session.tell({{"type", "account"},
                  {"cash", account.cash},
                  {"cash_reserved", account.cash_reserved},
                  {"shares", account.shares},
                  {"shares_reserved", account.shares_reserved},
                  {"orders", orders}});
}

void Lobby::send_leaders() {
    const std::int64_t price = mirror_.last_price() ? mirror_.last_price() : kPriceBeforeTrades;
    std::vector<std::pair<std::int64_t, AccountId>> worth;
    for (AccountId id = 0; id < kMaxAccounts; ++id) {
        const Account& account = mirror_.account(id);
        if (!account.open || (id >= kBotAccounts && !holder_[id])) continue;
        const std::int64_t shares = std::int64_t{account.shares} + account.shares_reserved;
        worth.emplace_back(account.cash + account.cash_reserved + shares * price, id);
    }
    const std::size_t count = std::min(kLeaders, worth.size());
    std::ranges::partial_sort(worth, worth.begin() + static_cast<int>(count), std::greater{});
    Json leaders = Json::array();
    for (std::size_t i = 0; i < count; ++i) {
        leaders.push_back({{"name", name_of(worth[i].second)},
                           {"bot", worth[i].second < kBotAccounts},
                           {"worth", worth[i].first}});
    }
    broadcast_(Json{{"type", "leaders"}, {"leaders", leaders}}.dump());
}

std::string Lobby::name_of(AccountId id) const {
    if (id == kMarketMaker) return "market-maker-bot";
    if (id < kBotAccounts) return "random-bot-" + std::to_string(id);
    return holder_[id] ? holder_[id]->name : "somebody who left";
}

Lobby::Json Lobby::status() const {
    return {{"type", "status"},     {"online", chip_.ready()}, {"simulated", simulated_},
            {"paused", paused_},    {"season", seasons_},      {"crashes", crashes_}};
}

// The levels as last published, so the changes that follow fit on top.
Lobby::Json Lobby::book() const {
    Json levels = Json::array();
    for (const Side side : {Side::Buy, Side::Sell}) {
        for (Price price = kMinPrice; price <= kMaxPrice; ++price) {
            const std::uint32_t quantity = published_[static_cast<std::size_t>(side)][price];
            if (quantity != 0) levels.push_back({text_of(side), price, quantity});
        }
    }
    return {{"type", "book"}, {"levels", levels}};
}

// ---------------------------------------------------------------------------------------------
// Admin
// ---------------------------------------------------------------------------------------------

void Lobby::set_paused(bool paused) {
    paused_ = paused;
    broadcast_(status().dump());
}

bool Lobby::new_season() { return chip_.send({.type = CommandType::Reset}).has_value(); }

}  // namespace exchange
