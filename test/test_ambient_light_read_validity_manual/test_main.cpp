#include <cstdio>
#include "Wire.h"
#include "Arduino.h"
#include "fxc/millis.hpp"
#include "hardware/ambient_light_sensors.hpp"
#include "SparkFun_VEML6030_Ambient_Light_Sensor.h"

namespace {
bool deferredAmbientStartup() {
    fxc::ScopedMillisProviderOverride clock(&fxc::ManualMillisProvider);
    fxc::ManualMillis::SetNowMs(50U);
    TwoWire startupBus;
    hardware::AmbientLightSensors startup;
    startup.BeginDeferred(startupBus);
    if (!startup.IsStarting() || startup.IsInitialized() ||
        startupBus.transmissionCount != 4U) {
        std::puts("FAIL deferred ambient startup did not power both sensors once");
        return false;
    }
    if (startup.PollBegin() || startupBus.transmissionCount != 4U) {
        std::puts("FAIL deferred ambient startup probed before its power-on interval");
        return false;
    }
    fxc::ManualMillis::SetNowMs(53U);
    if (startup.PollBegin() || startupBus.transmissionCount != 4U) {
        std::puts("FAIL deferred ambient startup completed before four milliseconds");
        return false;
    }
    fxc::ManualMillis::SetNowMs(54U);
    if (!startup.PollBegin() || startup.IsStarting() || !startup.IsInitialized() ||
        !startup.IsPoweredOn()) {
        std::puts("FAIL deferred ambient startup did not complete at four milliseconds");
        return false;
    }
    const auto completedTransmissions = startupBus.transmissionCount;
    if (!startup.PollBegin() || startupBus.transmissionCount != completedTransmissions) {
        std::puts("FAIL completed ambient startup repeated initialization traffic");
        return false;
    }
    return true;
}
}

int main() {
    if (!deferredAmbientStartup()) return 1;
    TwoWire bus;
    SparkFun_Ambient_Light sensor(0x48);
    if(!sensor.begin(bus)) return 1;
    for(unsigned failure=1;failure<=3;++failure) {
        bus.readTransaction=0;bus.failTransaction=failure;bus.shortTransaction=0;
        if(sensor.readLight()!=0 || sensor.lastReadOk()) { std::printf("FAIL failed transaction %u became valid lux\n",failure);return 1; }
        bus.readTransaction=0;bus.failTransaction=0;bus.shortTransaction=failure;
        if(sensor.readLight()!=0 || sensor.lastReadOk()) { std::printf("FAIL short transaction %u became valid lux\n",failure);return 1; }
        bus.readTransaction=0;bus.shortTransaction=0;
        if(sensor.readLight()==0 || !sensor.lastReadOk()) { std::puts("FAIL normal read did not recover");return 1; }
    }
    std::puts("VEML read validity: data/gain/integration NACK + short-read failures cannot become lux; next read recovers.");
    return 0;
}
