// The messages between the relay and the chip, and the only code that turns them into bytes and
// back. Both sides compile this file. docs/PROTOCOL.md describes the bytes and the conversation.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

#include "exchange/exchange.hpp"

namespace exchange {

inline constexpr std::uint8_t kProtocolVersion = 1;
inline constexpr std::size_t kMaxFrame = 1024;  // bytes in one WebSocket message
inline constexpr std::size_t kHeaderBytes = 6;  // type 1, body length 1, sequence 4

// Every message carries a sequence number. In both Hellos it is "the next number I expect from
// you", which is all a reconnect needs. The numbers wrap around after 4,294,967,295.

// Relay to chip.
struct RelayHello {
    std::uint8_t version{kProtocolVersion};
};
// Sequence: the next event the relay expects, so the chip can forget all earlier ones.
struct Ack {};
// Command from exchange.hpp is sent as it is. Sequence: its place in the command stream.

// Chip to relay.
struct ChipHello {
    std::uint8_t version{kProtocolVersion};
    std::uint32_t boot_id{};      // random at each start, so a new value means the state is gone
    std::uint32_t first_event{};  // the oldest event the chip still holds
};
// One result. Sequence: its place in the event stream.
struct EventRecord {
    std::uint32_t command{};  // sequence number of the command that caused it
    bool last{};              // true on the final event of that command
    Event event{};
};
// How the chip is doing, once a second. Latest wins, so it is not numbered and never resent.
struct Stats {
    std::uint32_t uptime_s{};
    std::uint32_t commands{};
    std::uint32_t trades{};
    std::uint16_t open_orders{};
    std::uint32_t free_ram{};      // internal RAM in bytes, now
    std::uint32_t min_free_ram{};  // and the lowest since the start
    std::int16_t temperature_tenths{};
    std::int8_t signal_dbm{};
    std::uint16_t command_queue_peak{};
    std::uint16_t event_queue_peak{};
    // Time inside Exchange::apply() for all commands except Reset, in nanoseconds.
    std::uint32_t p50_ns{};
    std::uint32_t p99_ns{};
    std::uint32_t p999_ns{};
    std::uint32_t max_ns{};
};

namespace wire {

template <class T> inline constexpr std::uint8_t kType = 0;
template <> inline constexpr std::uint8_t kType<RelayHello> = 1;
template <> inline constexpr std::uint8_t kType<Command> = 2;
template <> inline constexpr std::uint8_t kType<Ack> = 3;
template <> inline constexpr std::uint8_t kType<ChipHello> = 17;
template <> inline constexpr std::uint8_t kType<EventRecord> = 18;
template <> inline constexpr std::uint8_t kType<Stats> = 19;

// The field order of each message. Size, encoding and decoding all come from this one list, so
// they cannot disagree.
template <class Io> constexpr void fields(Io& io, RelayHello& m) { io(m.version); }
template <class Io> constexpr void fields(Io&, Ack&) {}
template <class Io> constexpr void fields(Io& io, Command& m) {
    io(m.type), io(m.side), io(m.order_type), io(m.account), io(m.price), io(m.quantity);
    io(m.order);
}
template <class Io> constexpr void fields(Io& io, ChipHello& m) {
    io(m.version), io(m.boot_id), io(m.first_event);
}
template <class Io> constexpr void fields(Io& io, EventRecord& m) {
    io(m.command), io(m.last);
    Event& e = m.event;
    io(e.type), io(e.reason), io(e.side), io(e.account), io(e.counterparty), io(e.price);
    io(e.quantity), io(e.order), io(e.resting_order);
}
template <class Io> constexpr void fields(Io& io, Stats& m) {
    io(m.uptime_s), io(m.commands), io(m.trades), io(m.open_orders), io(m.free_ram);
    io(m.min_free_ram), io(m.temperature_tenths), io(m.signal_dbm), io(m.command_queue_peak);
    io(m.event_queue_peak), io(m.p50_ns), io(m.p99_ns), io(m.p999_ns), io(m.max_ns);
}

// The largest named value of each enum. Anything above it is refused. The enums have no gaps.
constexpr CommandType last_of(CommandType) { return CommandType::Reset; }
constexpr EventType last_of(EventType) { return EventType::Reset; }
constexpr Reason last_of(Reason) { return Reason::AccountClosing; }
constexpr Side last_of(Side) { return Side::Sell; }
constexpr OrderType last_of(OrderType) { return OrderType::Market; }

struct Sizer {
    std::size_t bytes{};
    template <class T> constexpr void operator()(const T&) { bytes += sizeof(T); }
};

template <class T> inline constexpr std::size_t kBodyBytes = [] {
    Sizer sizer;
    T body{};
    fields(sizer, body);
    return sizer.bytes;
}();

// Lowest byte first, whatever the CPU does.
struct Writer {
    std::uint8_t* out;

    template <class T> void operator()(const T& value) {
        auto bits = static_cast<std::uint32_t>(value);
        for (std::size_t i = 0; i < sizeof(T); ++i, bits >>= 8) {
            *out++ = static_cast<std::uint8_t>(bits);
        }
    }
};

// Does not check lengths. The caller has compared the body length with kBodyBytes.
struct Reader {
    const std::uint8_t* in;
    bool ok{true};

    template <class T> void operator()(T& value) {
        std::uint32_t bits = 0;
        for (std::size_t i = 0; i < sizeof(T); ++i) bits |= std::uint32_t{*in++} << (8 * i);
        if constexpr (std::is_same_v<T, bool>) {
            ok = ok && bits <= 1;
            value = bits == 1;
        } else {
            if constexpr (std::is_enum_v<T>) {
                ok = ok && bits <= static_cast<std::uint32_t>(last_of(T{}));
            }
            value = static_cast<T>(bits);
        }
    }
};

}  // namespace wire

// Packs messages into one frame.
class FrameWriter {
public:
    explicit FrameWriter(std::span<std::uint8_t, kMaxFrame> buffer) : buffer_{buffer} {}

    // False, and nothing added, when the message does not fit any more.
    template <class T> bool add(std::uint32_t sequence, T body) {
        static_assert(wire::kType<T> != 0 && wire::kBodyBytes<T> <= 255);
        if (kMaxFrame - size_ < kHeaderBytes + wire::kBodyBytes<T>) return false;
        wire::Writer write{buffer_.data() + size_};
        write(wire::kType<T>);
        write(static_cast<std::uint8_t>(wire::kBodyBytes<T>));
        write(sequence);
        wire::fields(write, body);
        size_ += kHeaderBytes + wire::kBodyBytes<T>;
        return true;
    }

    std::span<const std::uint8_t> frame() const { return buffer_.first(size_); }

private:
    std::span<std::uint8_t, kMaxFrame> buffer_;
    std::size_t size_{};
};

// Calls on_message(sequence, body) for each message in a frame. Accepts only the listed types.
// Returns false at the first message that is unknown, has a wrong length or a bad enum value, and
// when on_message returns false. Messages before that one have been delivered by then, so the
// caller has to close the connection.
template <class... Accepted, class OnMessage>
bool read_frame(std::span<const std::uint8_t> frame, OnMessage&& on_message) {
    while (!frame.empty()) {
        if (frame.size() < kHeaderBytes) return false;
        const std::uint8_t type = frame[0];
        const std::size_t length = frame[1];
        std::uint32_t sequence = 0;
        wire::Reader{frame.data() + 2}(sequence);
        frame = frame.subspan(kHeaderBytes);
        if (frame.size() < length) return false;

        const auto try_type = [&]<class T>(std::type_identity<T>) {
            if (type != wire::kType<T> || length != wire::kBodyBytes<T>) return false;
            T body{};
            wire::Reader read{frame.data()};
            wire::fields(read, body);
            return read.ok && on_message(sequence, body);
        };
        if (!(try_type(std::type_identity<Accepted>{}) || ...)) return false;
        frame = frame.subspan(length);
    }
    return true;
}

}  // namespace exchange
