#include "exchange/chip_session.hpp"

namespace exchange {

void ChipSession::connected() { phase_ = Phase::SendHello; }

void ChipSession::disconnected() { phase_ = Phase::Offline; }

bool ChipSession::receive(std::span<const std::uint8_t> frame) {
    return read_frame<RelayHello, Command, Ack>(
        frame, [this](std::uint32_t sequence, const auto& message) { return on(sequence, message); });
}

std::span<const std::uint8_t> ChipSession::next_frame(std::span<std::uint8_t, kMaxFrame> buffer) {
    FrameWriter writer{buffer};
    if (phase_ == Phase::SendHello) {
        writer.add(commands_.next(), ChipHello{.boot_id = boot_id_, .first_event = events_.begin()});
        phase_ = Phase::AwaitHello;
    } else if (phase_ == Phase::Ready) {
        for (const std::uint32_t end = events_.end(); sent_ != end; ++sent_) {
            if (!writer.add(sent_, events_[sent_])) break;
        }
    }
    return writer.frame();
}

// The relay has everything before next_event, which cannot be past limit. The numbers wrap around,
// so compare distances from the oldest event.
bool ChipSession::confirm(std::uint32_t next_event, std::uint32_t limit) {
    const std::uint32_t oldest = events_.begin();
    if (next_event - oldest > limit - oldest) return false;
    events_.release(next_event);
    return true;
}

bool ChipSession::on(std::uint32_t sequence, const RelayHello& hello) {
    if (phase_ != Phase::AwaitHello || hello.version != kProtocolVersion) return false;
    // Events sent just before the last connection broke may have arrived.
    if (!confirm(sequence, events_.end())) return false;
    sent_ = sequence;
    phase_ = Phase::Ready;
    return true;
}

bool ChipSession::on(std::uint32_t sequence, const Command& command) {
    if (phase_ != Phase::Ready || sequence != commands_.next() || commands_.free() == 0) return false;
    commands_.push(command);
    return true;
}

bool ChipSession::on(std::uint32_t sequence, const Ack&) {
    return phase_ == Phase::Ready && confirm(sequence, sent_);
}

}  // namespace exchange
