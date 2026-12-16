"""Check the staged SDR++ test run, including stream handoff and CS12 framing."""
import os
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
    rows = [dict(re.findall(r"([a-z_]+)=(-?[0-9.]+)", line))
            for line in text.splitlines() if f"PlutoRX {mode} target={rate} " in line]
    if len(rows) < 4:
        raise SystemExit("Too few reports")
    requested = int(os.getenv("PLUTO_FIXTURE_BUFFERS", "16"))
    fallback = requested == 16 and any(k in os.environ for k in
                                       ("PLUTO_FIXTURE_REJECT16", "PLUTO_FIXTURE_FAIL16"))
    calls = [int(x) for x in re.findall(r"fixture requested=(\d+)", text)]
    if calls != ([16, 8] if fallback else [requested]):
        raise SystemExit("Incorrect kernel buffer negotiation")
    for row in rows:
        if int(row["buffers"]) != (8 if fallback else requested):
            raise SystemExit("Incorrect reported buffer count")
        if not (int(row["refills"]) > 0 and 0 <= float(row["avg_ms"]) <= float(row["peak_ms"])):
            raise SystemExit("Invalid timing statistics")
    if "PLUTO_FIXTURE_DELAY" in os.environ:
        if float(rows[0]["peak_ms"]) < 124 or not int(rows[0]["slow"]):
            raise SystemExit("Injected slow refill missing")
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
    startup = int("PLUTO_FIXTURE_STARTUP" in os.environ)
    later = "PLUTO_FIXTURE_LATER" in os.environ
    stuck = "PLUTO_FIXTURE_STUCK" in os.environ
    stale = int("PLUTO_FIXTURE_STALE" in os.environ)
    baseline = -1 if stale and stuck else 0
    startup = int(startup or (stale and stuck))
    if "PLUTO_FIXTURE_SLOW_POLL" in os.environ:
        parallel = [int(x) for x in re.findall(r"fixture concurrent_refills=(\d+)", text)]
        if not parallel or max(parallel) < 2 or max(float(r["poll_ms"]) for r in rows) < 124:
            raise SystemExit("No evidence of concurrent refills during slow polling")
    for row in rows:
        if int(row["pre_open"]) != stale or int(row["baseline"]) != baseline:
            raise SystemExit("Incorrect pre-open flag or clear verification")
        stream = int(later and not (startup and stuck))
        observed = int(row["overflow"])
        if int(row["startup"]) != startup or observed > stream:
            raise SystemExit("Incorrect startup or stream count")
        if float(row["elapsed"]) < 1.3 and observed:
            raise SystemExit("Startup flag counted as a streaming overflow")
        if float(row["elapsed"]) >= 2.5 and observed != stream:
            raise SystemExit("Streaming flag missed or counted repeatedly")
        if int(row["clear_pending"]) != int(stuck and (startup or observed)):
            raise SystemExit("Unexpected pending DMA clear")
    if any(int(last[field]) for field in ("short", "gaps")):
        raise SystemExit("Unexpected short transfer or discontinuity")
    if mode == "cs12" and abs(int(last["sync"]) - int(last["delivered"]) / 262144) > 2:
        raise SystemExit("Unexpected CS12 sync count")
    if abs(measured / rate - 1) > 0.005:
        raise SystemExit("Delivery outside 0.5% rate tolerance")


if __name__ == "__main__":
    log, mode, rate, rx, minimum = sys.argv[1:]
    check(log, mode, int(rate), rx, float(minimum))
