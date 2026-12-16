# Tezuka PlutoSDR receive modes

Choose the RF input and IQ mode before starting reception. Both selections are saved per device.
Use CS16 for stock firmware. Packed modes require matching logic on the device. A model name or an
IIO scan result alone cannot confirm support.

| Wire mode | Channels within one RX pair | Bytes per complex sample | Example payload |
| --- | --- | ---: | ---: |
| CS16 | I and Q | 4 | 28 MS/s at 112 MB/s |
| CS8 | I | 2 | 56 MS/s at 112 MB/s |
| CS12 (framed) | Q | 3 plus framing | 37 MS/s at about 111 MB/s |

CS12 expects a 24-byte sync burst every 262144 samples. The decoder waits for a marker before
publishing samples. The legacy marker ending in 0x24 replaces eight samples, so the decoder repeats
the last sample eight times. The additive marker ending in 0x25 inserts metadata without replacing
samples. Streams without markers stay unlocked. A missing marker, a counter jump, a change of
framing or an unexpected frame length increments the discontinuity count. This counts events,
not the number of missing samples.

## Interpreting performance

A reader copies completed IIO refills into three preallocated slots. A second thread converts IQ
and hands up to 65536 samples at a time to SDR++. A full queue blocks the reader. A short read
publishes only the valid data, and an invalid refill stops the worker. Stop and restart the receiver
after an error. During streaming a separate thread checks DMA and gain status every
500 ms after the preceding check completes. It stops before buffer teardown.
Initial status checks run synchronously to bracket the buffer open.

The PlutoRX log records cumulative raw bytes, samples handed to SDR++, short reads, waits for a
free slot, observed DMA overflow flags, sync markers and discontinuities. The displayed MS/s is the
delivery rate over the last reporting interval. For a longer window divide the difference in
delivered counts by the difference in elapsed seconds. The target is the requested rate.
Hardware flags can coalesce. A clean CS8 counter alone cannot prove sample continuity.

## Offline tests

The unit test needs a C++17 compiler. The GUI test needs a staged Linux installation built against
libiio 0.26, its development headers, X11 development headers, Xvfb, xauth, Bash and Python 3.
Pass the installation prefix containing bin/sdrpp and lib/sdrpp/plugins. Run from this directory.

```sh
g++ -std=c++17 -O1 -g -pthread -fsanitize=address,undefined tests/packed_iq.cpp -o /tmp/pluto-test
/tmp/pluto-test
tests/offline.sh "$prefix" cs8 56000000 78 rx1 >cs8.log 2>&1
python3 tests/check.py cs8.log cs8 56000000 rx1 60
tests/offline.sh "$prefix" cs12 39300000 78 rx1 >cs12.log 2>&1
python3 tests/check.py cs12.log cs12 39300000 rx1 60
```

The runner uses a private configuration, a paced libiio test library, WFM with a null sink,
a 65536-point FFT at 20 Hz and a virtual display. It checks library resolution before launching.
The last argument selects rx1 or rx2. The checker uses the third report as the start of the
measurement window, requires the specified minimum duration, checks the scan mask, and allows
0.5% rate error. It reports queue waits separately. The fixture can catch up after delays.
Set PLUTO_FIXTURE_FAULT=1 for a separate negative test that starts with a half refill and ends
with error -5. Expect a single short read, an error log, no further deliveries and clean exit.

Live testing additionally needs an independent continuity check with a known test pattern or
sample counter, measured transport throughput and an audio sink check. Record the board image,
firmware, link, rate, format, DSP settings and duration. An offline pass does not test the board,
the network, the physical audio path or the sustained rate of iiod.

## Startup and streaming overflows

The host allocates all three queue slots before opening the IIO buffer.
The source checks the sticky DMA overflow flag for each buffer creation
attempt, including a retry with fewer buffers. The log shows three values
for the successful attempt. Unknown values appear as -1 in logs.

* `pre_open` records the flag before the buffer opens.
* `baseline` records the verified state after clearing only the overflow bit.
  If the bit was already zero, no write is needed. A failed write gives -1.
* `startup` records the flag immediately after creation, before the first
  refill. With a zero baseline, a set bit appeared between those checks.
  This alone cannot establish sample loss or pinpoint its cause.

The source clears a set startup bit. The `overflow` counter tracks subsequent
observations during streaming. A failed clear sets `clear_pending=1` and
leaves status unknown until a successful retry. An uncleared latch counts
only once. The periodic thread reports peak transaction time in `poll_ms`.

Set PLUTO_FIXTURE_STALE=1 to start with a pre-existing flag or
PLUTO_FIXTURE_SLOW_POLL=1 to check concurrent refills during 125 ms polls.
Set PLUTO_FIXTURE_STARTUP=1 to simulate a flag at buffer creation,
PLUTO_FIXTURE_LATER=1 for another flag after 1.3 seconds, or
PLUTO_FIXTURE_STUCK=1 to simulate unsuccessful clears. The offline checker
expects a clean run by default. For injected flags pass the same environment
variables to both offline.sh and check.py.

## Buffer depth and timing

The source requests 16 IIO buffers by default. An existing per-device
`kernelBuffers` setting of 8 is honored. If requesting or opening 16 fails,
the source retries with 8. The log shows the accepted request or 0 if
the backend uses its default.

The source panel shows delivered MS/s and, for CS12, Sync and Gaps.
It shows active stream overflow and gain overdrive warnings. Startup
flags, cumulative overflows, buffer depth and timing remain in the logs.

Actual hardware depth and loss depend on the backend. A larger queue may add
latency and requires more device memory.

Each PlutoRX interval includes the buffer count, number of refills, average
and peak milliseconds inside iio_buffer_refill, a slow count for calls taking
over twice the nominal payload duration, and peak status polling time in ms.
A delayed refill can include network
and device delays as well as local scheduling. The timing cannot isolate them.

On x86-64 with GCC or Clang, framed CS12 selects AVX2 at runtime when supported.
Other builds use the scalar implementation. Only complete, synchronized bursts
enter the vector loop. The raw queue owns a copy because libiio can overwrite
the buffer on the next refill. The SDR++ frame ring exchanges its ready buffer
with the output allocation to avoid copying the expanded float IQ again.

Use PLUTO_FIXTURE_REJECT16=1 or PLUTO_FIXTURE_FAIL16=1 to test failure at
request or open, PLUTO_FIXTURE_BUFFERS=8 for the explicit smaller setting,
and PLUTO_FIXTURE_DELAY=1 to inject a 125 ms first refill. Pass these to both
offline.sh and check.py.
