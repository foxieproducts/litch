#ifdef ARDUINO

#include "firmware/firmware_app.hpp"

void setup() {
    firmware::Setup();
}

void loop() {
    firmware::Loop();
}

#endif
