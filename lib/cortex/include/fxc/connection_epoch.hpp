// SPDX-License-Identifier: MPL-2.0
// Copyright (c) Foxie Products, LLC
#pragma once

#include <atomic>
#include <cstdint>

namespace fxc {

// Owns connection-generation admission and notification-subscription
// projection. Product cleanup is supplied at the transition point.
class ConnectionEpoch final {
public:
  using Hook = void (*)(void *);

  uint32_t AdvanceConnectionEpoch() {
    return ingressConnectionEpoch_.fetch_add(1U, std::memory_order_acq_rel) + 1U;
  }

  uint32_t CurrentConnectionEpoch() const {
    return ingressConnectionEpoch_.load(std::memory_order_acquire);
  }

  bool OwnsConnectionEpoch(uint32_t connectionEpoch) const {
    return connectionEpoch != 0U &&
           connectionEpoch == CurrentConnectionEpoch() &&
           connectionEpoch == activeConnectionEpoch_.load(std::memory_order_acquire);
  }

  void ResetConnectionState(Hook releaseTrackedControlRequests = nullptr,
                            void *releaseContext = nullptr) {
    activeConnectionEpoch_.store(AdvanceConnectionEpoch(), std::memory_order_release);
    if (releaseTrackedControlRequests != nullptr) {
      releaseTrackedControlRequests(releaseContext);
    }
    subscriptionValue_.store(0U, std::memory_order_release);
    ingressSubscriptionValue_.store(0U, std::memory_order_release);
    ingressSubscriptionEpoch_.store(0U, std::memory_order_release);
    ingressSubscriptionRevision_.fetch_add(1U, std::memory_order_acq_rel);
  }

  bool ActivateConnectionEpoch(uint32_t connectionEpoch,
                               Hook releaseTrackedControlRequests = nullptr,
                               void *releaseContext = nullptr,
                               Hook activationRaceHook = nullptr,
                               void *activationHookContext = nullptr) {
    if (connectionEpoch == 0U || connectionEpoch != CurrentConnectionEpoch()) {
      return false;
    }
    activeConnectionEpoch_.store(connectionEpoch, std::memory_order_release);
    if (releaseTrackedControlRequests != nullptr) {
      releaseTrackedControlRequests(releaseContext);
    }
    bool hookCalled = false;
    for (;;) {
      const uint32_t revision =
          ingressSubscriptionRevision_.load(std::memory_order_acquire);
      const uint16_t projectedSubscription =
          ingressSubscriptionEpoch_.load(std::memory_order_acquire) == connectionEpoch
              ? ingressSubscriptionValue_.load(std::memory_order_acquire)
              : 0U;
      if (!hookCalled && activationRaceHook != nullptr) {
        hookCalled = true;
        activationRaceHook(activationHookContext);
      }
      subscriptionValue_.store(projectedSubscription, std::memory_order_release);
      if (ingressSubscriptionRevision_.load(std::memory_order_acquire) == revision) {
        break;
      }
    }
    return true;
  }

  void OnReadWriteSubscribe(uint16_t value) {
    const uint32_t connectionEpoch = CurrentConnectionEpoch();
    ingressSubscriptionValue_.store(value, std::memory_order_relaxed);
    ingressSubscriptionEpoch_.store(connectionEpoch, std::memory_order_release);
    ingressSubscriptionRevision_.fetch_add(1U, std::memory_order_acq_rel);
    if (OwnsConnectionEpoch(connectionEpoch)) {
      subscriptionValue_.store(value, std::memory_order_release);
    }
  }

  uint16_t SubscriptionValue() const {
    return subscriptionValue_.load(std::memory_order_acquire);
  }

  bool HasReadWriteSubscription() const {
    return (SubscriptionValue() & 0x03U) != 0U;
  }

  uint32_t ActiveConnectionEpoch() const {
    return activeConnectionEpoch_.load(std::memory_order_acquire);
  }

  uint16_t IngressSubscriptionValue() const {
    return ingressSubscriptionValue_.load(std::memory_order_acquire);
  }

  uint32_t IngressSubscriptionEpoch() const {
    return ingressSubscriptionEpoch_.load(std::memory_order_acquire);
  }

  uint32_t IngressSubscriptionRevision() const {
    return ingressSubscriptionRevision_.load(std::memory_order_acquire);
  }

private:
  std::atomic<uint16_t> subscriptionValue_{0U};
  std::atomic<uint16_t> ingressSubscriptionValue_{0U};
  std::atomic<uint32_t> ingressSubscriptionEpoch_{0U};
  std::atomic<uint32_t> ingressSubscriptionRevision_{0U};
  std::atomic<uint32_t> ingressConnectionEpoch_{1U};
  std::atomic<uint32_t> activeConnectionEpoch_{1U};
};

} // namespace fxc
