"""Serial reader that avoids pyserial in_waiting/ClearCommError on Win USB CDC."""
import sys
import time

import serial

port = sys.argv[1] if len(sys.argv) > 1 else "COM40"
baud = int(sys.argv[2]) if len(sys.argv) > 2 else 115200

ser = serial.Serial()
ser.port = port
ser.baudrate = baud
ser.timeout = 0.2
ser.dsrdtr = False
ser.rtscts = False
ser.open()
print(f"open {port} {baud} — press RESET on board; Ctrl+C to quit", flush=True)
time.sleep(0.3)

try:
    while True:
        chunk = ser.read(512)  # do NOT use in_waiting on this driver
        if chunk:
            sys.stdout.write(chunk.decode("utf-8", errors="replace"))
            sys.stdout.flush()
except KeyboardInterrupt:
    print("\nbye")
finally:
    ser.close()
