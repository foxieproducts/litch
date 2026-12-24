#pragma once

#include <cstdint>

#include "fxc/console.hpp"

namespace modules {

class ConsoleJokes final {
  public:
    bool Handle(fxc::Console& console, const fxc::Console::Args& args);

  private:
    uint8_t m_listReply = 0U;
    uint8_t m_cdReply = 0U;
    uint8_t m_lightsReply = 0U;
};

} // namespace modules
