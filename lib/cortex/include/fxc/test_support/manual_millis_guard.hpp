// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC

#pragma once

#include "fxc/millis.hpp"

namespace fxc::test_support {

class ManualMillisGuard final {
  public:
    ManualMillisGuard() : m_override(&fxc::ManualMillisProvider) {}
    ~ManualMillisGuard() = default;

    ManualMillisGuard(const ManualMillisGuard&) = delete;
    ManualMillisGuard& operator=(const ManualMillisGuard&) = delete;

  private:
    fxc::ScopedMillisProviderOverride m_override;
};

} // namespace fxc::test_support
