#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

// Strict Single-Producer Single-Consumer (SPSC) stereo 16-bit PCM ring buffer.
// Producer writes only `wr`; consumer writes only `rd`.
struct StereoRing {
    static constexpr uint32_t CAP = 8192; // ~170 ms at 48 kHz
    static constexpr uint32_t MASK = CAP - 1;

    int16_t data[CAP * 2]{};
    std::atomic<uint32_t> rd{0};
    std::atomic<uint32_t> wr{0};
    std::atomic<uint64_t> overflows{0};

    uint32_t available() const {
        return wr.load(std::memory_order_acquire) - rd.load(std::memory_order_acquire);
    }

    // Consumer-only reset (never called by producer).
    void drain() {
        rd.store(wr.load(std::memory_order_acquire), std::memory_order_release);
    }

    // Producer-only write. Pass nullptr to push silence.
    void push(const int16_t* stereo, uint32_t frames) {
        uint32_t w = wr.load(std::memory_order_relaxed);
        uint32_t r = rd.load(std::memory_order_acquire);
        uint32_t freeSpace = CAP - (w - r);
        if (frames > freeSpace) {
            overflows.fetch_add(1, std::memory_order_relaxed);
            frames = freeSpace;
        }
        for (uint32_t i = 0; i < frames; i++) {
            uint32_t pos = ((w + i) & MASK) * 2;
            data[pos]     = stereo ? stereo[i * 2]     : 0;
            data[pos + 1] = stereo ? stereo[i * 2 + 1] : 0;
        }
        wr.store(w + frames, std::memory_order_release);
    }

    // Consumer-only peek at `offset` frames ahead of `rd`.
    bool peek(uint32_t offset, int16_t& l, int16_t& r) const {
        uint32_t curR = rd.load(std::memory_order_relaxed);
        uint32_t curW = wr.load(std::memory_order_acquire);
        if (offset >= (curW - curR)) return false;
        uint32_t pos = ((curR + offset) & MASK) * 2;
        l = data[pos];
        r = data[pos + 1];
        return true;
    }

    // Consumer-only advance.
    void consume(uint32_t frames) {
        uint32_t curR = rd.load(std::memory_order_relaxed);
        uint32_t curW = wr.load(std::memory_order_acquire);
        uint32_t avail = curW - curR;
        if (frames > avail) frames = avail;
        rd.store(curR + frames, std::memory_order_release);
    }
};

// Gentle linear-interpolation resampler to absorb Windows <-> Apple crystal clock drift.
struct AdaptivePuller {
    static constexpr double TARGET_FILL = 960.0; // 20 ms at 48 kHz
    double frac = 0.0;
    bool primed = false;
    int16_t lastL = 0, lastR = 0;
    uint64_t underruns = 0;

    void pull(StereoRing& ring, int16_t* outStereo, uint32_t outFrames) {
        uint32_t avail = ring.available();
        if (!primed) {
            if (avail < static_cast<uint32_t>(TARGET_FILL)) {
                memset(outStereo, 0, outFrames * 4);
                return;
            }
            primed = true;
        }
        if (avail > 3840) {
            ring.consume(avail - static_cast<uint32_t>(TARGET_FILL));
            avail = ring.available();
            frac = 0.0;
        }
        if (avail < outFrames + 4) {
            underruns++;
            primed = false;
            memset(outStereo, 0, outFrames * 4);
            return;
        }

        // Proportional rate nudge capped at +-0.2% (inaudible, prevents drift forever).
        double step = 1.0 + (static_cast<double>(avail) - TARGET_FILL) * 0.000004;
        if (step < 0.998) step = 0.998;
        if (step > 1.002) step = 1.002;

        for (uint32_t i = 0; i < outFrames; i++) {
            uint32_t idx = static_cast<uint32_t>(frac);
            double a = frac - static_cast<double>(idx);
            int16_t l0 = lastL, r0 = lastR, l1 = lastL, r1 = lastR;
            if (ring.peek(idx, l0, r0)) {
                if (!ring.peek(idx + 1, l1, r1)) { l1 = l0; r1 = r0; }
                lastL = l0; lastR = r0;
            }
            double lf = l0 + (l1 - l0) * a;
            double rf = r0 + (r1 - r0) * a;
            if (lf > 32767.0) lf = 32767.0; else if (lf < -32768.0) lf = -32768.0;
            if (rf > 32767.0) rf = 32767.0; else if (rf < -32768.0) rf = -32768.0;
            outStereo[i * 2]     = static_cast<int16_t>(lrint(lf));
            outStereo[i * 2 + 1] = static_cast<int16_t>(lrint(rf));
            frac += step;
        }
        uint32_t consumed = static_cast<uint32_t>(frac);
        frac -= static_cast<double>(consumed);
        ring.consume(consumed);
    }
};

// Implicit feedback sample-count FIFO populated from EP 0x81 IN packets.
struct FbQueue {
    static constexpr uint32_t CAP = 64;
    static constexpr uint32_t MASK = CAP - 1;
    uint16_t q[CAP]{};
    uint32_t rd = 0, wr = 0;

    void push(uint16_t samples) {
        if ((wr - rd) >= CAP) rd++;
        q[wr++ & MASK] = samples;
    }
    uint16_t pop_or(uint16_t fallback) {
        return (rd == wr) ? fallback : q[rd++ & MASK];
    }
};

// Soft 2-note sine chime (200 ms @ 48 kHz) mixed into stereo PCM for connect/disconnect feedback.
struct ChimeGen {
    static constexpr uint32_t NOTE1 = 4320; // 90 ms
    static constexpr uint32_t NOTE2 = 5280; // 110 ms
    static constexpr uint32_t TOTAL = NOTE1 + NOTE2;
    double f1 = 0.0, f2 = 0.0, phase = 0.0;
    uint32_t pos = TOTAL;

    void start(double freq1, double freq2) { f1 = freq1; f2 = freq2; phase = 0.0; pos = 0; }
    bool active() const { return pos < TOTAL; }

    void mix(int16_t* stereo, uint32_t frames) {
        if (pos >= TOTAL) return;
        for (uint32_t i = 0; i < frames && pos < TOTAL; i++, pos++) {
            bool second = (pos >= NOTE1);
            uint32_t nPos = second ? (pos - NOTE1) : pos;
            uint32_t nLen = second ? NOTE2 : NOTE1;
            double freq = second ? f2 : f1;
            // Smooth sine half-wave envelope avoids clicks at note edges.
            double env = sin(3.14159265358979323846 * static_cast<double>(nPos) / static_cast<double>(nLen));
            int32_t s = static_cast<int32_t>(lrint(sin(phase) * env * 4500.0));
            phase += 2.0 * 3.14159265358979323846 * freq / 48000.0;
            if (phase >= 2.0 * 3.14159265358979323846) phase -= 2.0 * 3.14159265358979323846;

            for (int c = 0; c < 2; c++) {
                int32_t v = static_cast<int32_t>(stereo[i * 2 + c]) + s;
                if (v > 32767) v = 32767; else if (v < -32768) v = -32768;
                stereo[i * 2 + c] = static_cast<int16_t>(v);
            }
        }
    }
};
