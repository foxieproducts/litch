# Acknowledgements

Thank you to the players, testers and contributors who tried Litch on real boards,
reported problems and helped document how to play and build it.

## The chess engines behind Litch

Litch-Max 1.1.0 owes its new Classic playing strength to Jan Blaha and the ESP32 Rust Chess project. They released a trained neural network that fits in about 100 KB, the search that puts its evaluations to work, and vector routines for the ESP32-S3. Their MIT grant explicitly covers the trained weights. The project credits Timmy6942025’s tinychess and its predecessor, Folkert van Heusden’s Dog, for the search and evaluation lineage. Gissio’s mcu-max and H.G. Muller’s micro-Max underpin the Classic board representation and legal moves that Litch continues to use. [ESP32 Rust Chess and network credits](https://github.com/j3corre/esp32-rust-chess/blob/86d351b5ce89d990fbda38f4ac86dda63473ddb5/THIRD_PARTY.md) · [tinychess](https://github.com/Timmy6942025/tinychess/tree/dfa7fc7f45f4741827cb5be51342f4140669ce63) · [Dog](https://github.com/folkertvanheusden/Dog/tree/55aefddecea89cb9ec0d2aef582892848868e1ba) · [mcu-max and micro-Max](lib/litch-max/docs/mcu_max_provenance.md)

Foxie ported this work to C++ and integrated it with the offline board, its difficulty levels, Hint, Coach and Duck chess. The validation system checks the actual trained network against the original Rust arithmetic, replays searches measured on the S3, and plays openings with both colors on the same work budget the board can sustain. It also exercises the Hall sensors, undo, lights and app-to-board interactions. That work caught a missed quiet mate defense and gives players a measured account of what the board can do. [Engine provenance and original licenses](lib/litch-max/vendor/esp32-rust-chess/README.md) · [Calibration method](tools/elo/README.md) · [Board validation](tools/qa/README.md)

Litch uses Flutter, CocoaPods, PlatformIO and Arduino, along with libraries
including mcu-max, ArduinoJson, NeoPixelBus, NimBLE-Arduino and flutter_reactive_ble.
Thank you to their maintainers and to SparkFun for the VEML6030 ambient-light library.

The [dependency inventory](docs/release/generated/dependency_inventory.md) lists
the components and versions. The [third-party notices](THIRD_PARTY_NOTICES.md)
credit their authors and provide the license terms.
