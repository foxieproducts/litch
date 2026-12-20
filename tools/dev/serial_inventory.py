"""Print pySerial endpoint metadata in a bounded child without opening a port."""

import json

from serial.tools import list_ports


def main() -> None:
    records = []
    for port in list_ports.comports():
        records.append({
            "port": port.device, "vid": port.vid, "pid": port.pid,
            "serial_number": port.serial_number, "location": port.location,
            "hwid": port.hwid, "description": port.description,
        })
    print(json.dumps(records))


if __name__ == "__main__":
    main()
