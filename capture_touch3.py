"""Capture the board log from COM23 for the GT911 diagnostic rounds.

Usage:  python capture_touch3.py [delay_seconds] [capture_seconds] [output] [--no-reset] [--port=COMxx]

The default leaves 20 s to get ready (put the finger on the panel) and then
records 60 s. The board is reset through the UART bridge (RTS -> EN, DTR -> IO0)
so the capture starts before the ROM prints anything.

The port is --port=COMxx, or GT911_PORT from the environment, or COM23 (the
CH340K this board is on). A reset through the bridge restarts the ESP32 only -
the touch controller keeps its power, so a capture taken right after the whole
board was unplugged and plugged back in still shows the table the controller
loaded from its own NVM at power-on, which is what the pre-reset probe prints.

--no-reset: do not pulse the reset line at all. It is for the cold-start question
(after the whole board was unplugged, whatever the touch controller loaded into
its config area at power-on is still there only while no reset followed), so the
port is opened and read as is. If opening the port alone resets the board, the
capture is a normal boot log instead - the reset lines of the log tell which one
it was.
"""
import os
import sys
import time

import serial

# This board is on COM23 (USB-SERIAL CH340K). Override with --port=COMxx or GT911_PORT.
PORT = os.environ.get("GT911_PORT", "COM23")
for _arg in sys.argv[1:]:
    if _arg.startswith("--port="):
        PORT = _arg.split("=", 1)[1]
args = [a for a in sys.argv[1:] if not a.startswith("--")]
NO_RESET = "--no-reset" in sys.argv
DELAY = float(args[0]) if len(args) > 0 else 20.0
SECONDS = float(args[1]) if len(args) > 1 else 60.0
OUTPUT = args[2] if len(args) > 2 else "monitor_touch3.txt"

print(f"waiting {DELAY:g} s before the capture - touch the panel once it starts")
time.sleep(DELAY)

if NO_RESET:
    # Open without touching the modem lines, then release them in case the driver
    # asserted them: the point is to keep whatever this power-up left in place.
    ser = serial.Serial()
    ser.port = PORT
    ser.baudrate = 115200
    ser.timeout = 0.2
    ser.dsrdtr = False
    ser.rtscts = False
    ser.open()
    ser.setDTR(False)
    ser.setRTS(False)
    time.sleep(0.2)
else:
    ser = serial.Serial(PORT, 115200, timeout=0.2)
    ser.setDTR(False)
    ser.setRTS(True)
    time.sleep(0.15)
    ser.setRTS(False)

ser.reset_input_buffer()

deadline = time.time() + SECONDS
with open(OUTPUT, "wb") as out:
    while time.time() < deadline:
        data = ser.read(8192)
        if data:
            out.write(data)
            out.flush()

ser.close()
print("captured", SECONDS, "seconds into", OUTPUT)
