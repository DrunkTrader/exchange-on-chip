// The board's light: a short green flash when the incoming order bought, red when it sold.
#pragma once

#include "exchange/exchange.hpp"

namespace light {

void start();                    // does nothing when no light is configured
void show(exchange::Side side);  // from any core, only leaves a note for a task on core 0

}  // namespace light
