#include "../src/playback_fifo.h"
#include <cassert>
#include <thread>

int main() {
    PlaybackFifo<int> fifo;
    fifo.reset(120, 4); // ten frames before playback starts
    int in[32], out[8];
    for (int i = 0; i < 32; ++i) in[i] = i + 1;
    fifo.push(in, 9);
    fifo.render(out, 4);
    for (int i = 0; i < 4; ++i) assert(!out[i]);
    fifo.push(in + 9, 1);
    fifo.render(out, 8);
    for (int i = 0; i < 8; ++i) assert(out[i] == i + 1);
    fifo.render(out, 4);
    assert(out[0] == 9 && out[1] == 10 && !out[2] && !out[3]);
    assert(fifo.starvations() == 1 && fifo.framesPlayed() == 10);
    fifo.push(in, 9);
    fifo.render(out, 4);
    assert(!out[0] && fifo.starvations() == 1);
    fifo.push(in + 9, 23); // wrap the write cursor
    for (int j = 0; j < 4; ++j) {
        fifo.render(out, 8);
        for (int i = 0; i < 8; ++i) assert(out[i] == in[8*j + i]);
    }
    fifo.push(in, 32);
    std::thread blocked([&] { fifo.push(in, 1); });
    fifo.stop();
    blocked.join();
    fifo.reset(48000, 800);
    fifo.render(out, 8);
    assert(!fifo.framesPlayed() && !fifo.starvations());
    for (auto v : out) assert(!v);
}
