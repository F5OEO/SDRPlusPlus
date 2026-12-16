"""Check the staged SDR++ test run, including stream handoff and CS12 framing."""
import re
import sys
from pathlib import Path


def check(path, mode, rate, input_name, minimum):
    text = Path(path).read_text(errors="replace")
    mask = {"cs8": 1, "cs12": 2, "cs16": 3}[mode]
    if input_name == "rx2":
        mask <<= 2
    if f"fixture mask={mask} rate={rate}\n" not in text or "Exiting successfully" not in text:
        raise SystemExit("Missing expected fixture or clean exit")
    if "ERROR" in text or "invalid refill" in text or "Running post-init for Radio" not in text:
        raise SystemExit("Check receiver errors and Radio configuration")
    rows = [dict(re.findall(r"([a-z]+)=([0-9.]+)", line))
            for line in text.splitlines() if f"PlutoRX {mode} target={rate} " in line]
    if len(rows) < 4:
        raise SystemExit("Too few reports")
    first, last = rows[2], rows[-1]
    duration = float(last["elapsed"]) - float(first["elapsed"])
    if duration < minimum:
        raise SystemExit("Run too short")
    count = int(last["delivered"]) - int(first["delivered"])
    measured = count / duration
    waits = int(last["waits"]) - int(first["waits"])
    print(f"{mode} {input_name} {duration:.3f}s {measured/1e6:.4f} MS/s, "
          f"full queue waits {waits} after warmup ({last['waits']} total), "
          f"sync {last['sync']}, gaps {last['gaps']}")
    if any(int(last[field]) for field in ("short", "overflow", "gaps")):
        raise SystemExit("Unexpected short transfer, overflow or discontinuity")
    if mode == "cs12" and abs(int(last["sync"]) - int(last["delivered"]) / 262144) > 2:
        raise SystemExit("Unexpected CS12 sync count")
    if abs(measured / rate - 1) > 0.005:
        raise SystemExit("Delivery outside 0.5% rate tolerance")


if __name__ == "__main__":
    log, mode, rate, rx, minimum = sys.argv[1:]
    check(log, mode, int(rate), rx, float(minimum))
