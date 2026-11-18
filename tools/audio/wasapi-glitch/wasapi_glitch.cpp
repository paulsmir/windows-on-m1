// wasapi_glitch.cpp - turn shared-mode render stutter into a number.
//
// A render thread plays a deterministic sawtooth through a WASAPI shared-mode
// stream that behaves like a low-latency browser client (event driven, one
// engine period buffered) or like a deep-buffered MME client (200 ms buffer,
// timer polled).  A high-priority capture thread records the same endpoint in
// loopback mode into a preallocated lock-free ring; an analyzer thread drains
// the ring and counts every frame whose step does not match the ramp.  Frames
// the loopback reader itself lost (DATA_DISCONTINUITY, device-position or QPC
// gap) form untrusted windows whose events are reported separately.
//
// Win32 / COM / WASAPI only.  Build: see build.ps1.
//
// Usage:
//   wasapi-glitch.exe [--mode chrome|deep] [--seconds N] [--device <substr>]
//                     [--amp A] [--legacy] [--list] [--selftest]
//
// stdout carries exactly one JSON object (or the self-test verdict); progress
// and warnings go to stderr.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include <mmreg.h>
#include <ksmedia.h>
#include <propidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

const int kRampFrames = 4800;  // 100 ms at 48 kHz

// ---------------------------------------------------------------------------
// Analyzer (pure: no I/O, no OS calls)
// ---------------------------------------------------------------------------

struct AnalyzerConfig {
    double sampleRate = 48000.0;
    int rampFrames = kRampFrames;
    double amp = 0.03;          // generator amplitude A (before gain)
    double tolerance = 0.25;    // fraction of g * step
    double epsilon = 1e-8;      // absolute slack in sample units
    double clusterMs = 2.0;
    double ignoreStartMs = 500.0;
    double ignoreEndMs = 200.0;
    double untrustedMarginMs = 20.0;
    int maxZeroRun = 4;         // more than this many exact-zero frames = silence
    int calibFrames = 4800;     // steps used for the gain estimate
};

struct AnalyzerEvent {
    int64_t startFrame = 0;     // relative to signal start
    int64_t lastFrame = 0;
    int64_t badSteps = 0;
    int64_t zeroFrames = 0;
    double firstRatio = 0.0;    // first bad step / (g * step)
};

struct Window {
    int64_t start = 0;          // relative to signal start
    int64_t frames = 0;
};

struct AnalyzerResult {
    bool signalSeen = false;
    bool calibrated = false;
    bool valid = false;
    std::string reason;
    double gain = 0.0;
    int64_t signalStartFrame = -1;  // absolute stream frame
    int64_t framesTotal = 0;
    double analyzedMs = 0.0;
    int64_t eventsTotal = 0;        // trusted events only
    std::vector<int64_t> perSecond; // trusted events only
    double longestSilenceMs = 0.0;  // trusted runs only
    std::vector<AnalyzerEvent> events;           // trusted, inside the window
    std::vector<AnalyzerEvent> untrustedEvents;  // overlapping an untrusted window
    std::vector<Window> untrustedWindows;        // merged, clipped to the window
    double untrustedMs = 0.0;
    double trustedFraction = 0.0;
};

class StutterAnalyzer {
public:
    explicit StutterAnalyzer(const AnalyzerConfig& cfg) : cfg_(cfg) {
        step_ = 2.0 * cfg_.amp / cfg_.rampFrames;
        clusterFrames_ = (int64_t)std::llround(cfg_.clusterMs * cfg_.sampleRate / 1000.0);
        marginFrames_ = (int64_t)std::llround(cfg_.untrustedMarginMs * cfg_.sampleRate / 1000.0);
        calib_.reserve((size_t)cfg_.calibFrames + 1);
        events_.reserve(65536);
        zeroRuns_.reserve(65536);
        untrusted_.reserve(4096);
    }

    // lr: interleaved L,R float frames.
    void feed(const float* lr, size_t frames) {
        for (size_t i = 0; i < frames; ++i) frame(lr[2 * i], lr[2 * i + 1]);
    }
    void feedSilence(size_t frames) {
        for (size_t i = 0; i < frames; ++i) frame(0.0f, 0.0f);
    }
    // Frames lost before they reached us: advance the timeline without data.
    // The step across the gap is still evaluated (and normally lands in the
    // untrusted window the caller marks).
    void feedGap(int64_t frames) {
        if (frames <= 0) return;
        endZeroRun();
        frames_ += frames;
    }
    // Mark [lastGood - margin, firstAfter + margin] (absolute frames) untrusted.
    void markUntrusted(int64_t lastGoodAbs, int64_t firstAfterAbs) {
        if (untrusted_.size() >= 1000000) return;
        untrusted_.push_back({lastGoodAbs - marginFrames_, firstAfterAbs + marginFrames_ + 1});
    }
    int64_t framesSeen() const { return frames_; }
    int64_t signalStartFrame() const { return signalStart_; }

    AnalyzerResult finish() const {
        AnalyzerResult r;
        r.framesTotal = frames_;
        r.signalStartFrame = signalStart_;
        r.signalSeen = signalStart_ >= 0;
        r.calibrated = calibrated_;
        r.gain = gain_;
        if (!r.signalSeen) { r.reason = "no non-zero frame in loopback"; return r; }
        if (!calibrated_) { r.reason = "ramp never calibrated (muted or no ramp)"; return r; }
        double gs = std::fabs(gain_ * step_);
        if (gs < 4.0 * cfg_.epsilon) {
            r.reason = "per-frame step below 4x quantization epsilon (raise --amp or volume)";
            return r;
        }
        const double rate = cfg_.sampleRate;
        int64_t rel = frames_ - signalStart_;  // frames since signal start
        int64_t winStart = (int64_t)std::llround(cfg_.ignoreStartMs * rate / 1000.0);
        int64_t winEnd = rel - (int64_t)std::llround(cfg_.ignoreEndMs * rate / 1000.0);
        if (winEnd <= winStart) { r.reason = "stream shorter than the ignore windows"; return r; }
        r.valid = true;
        r.analyzedMs = (winEnd - winStart) * 1000.0 / rate;

        // Untrusted windows: relative, sorted, merged, clipped to the analysis window.
        std::vector<std::pair<int64_t, int64_t>> u;
        for (const auto& w : untrusted_) {
            int64_t a = std::max(w.first - signalStart_, winStart);
            int64_t b = std::min(w.second - signalStart_, winEnd);
            if (b > a) u.push_back({a, b});
        }
        std::sort(u.begin(), u.end());
        std::vector<std::pair<int64_t, int64_t>> m;
        for (const auto& w : u) {
            if (!m.empty() && w.first <= m.back().second) m.back().second = std::max(m.back().second, w.second);
            else m.push_back(w);
        }
        int64_t untrustedFrames = 0;
        for (const auto& w : m) {
            untrustedFrames += w.second - w.first;
            r.untrustedWindows.push_back({w.first, w.second - w.first});
        }
        auto overlapsUntrusted = [&](int64_t a, int64_t b) {  // [a, b] inclusive
            for (const auto& w : m)
                if (a < w.second && b >= w.first) return true;
            return false;
        };
        r.untrustedMs = untrustedFrames * 1000.0 / rate;
        r.trustedFraction = 1.0 - (double)untrustedFrames / (double)(winEnd - winStart);

        size_t seconds = (size_t)((winEnd + (int64_t)rate - 1) / (int64_t)rate);
        r.perSecond.assign(seconds, 0);
        for (const AnalyzerEvent& e : events_) {
            if (e.startFrame < winStart || e.startFrame >= winEnd) continue;
            if (overlapsUntrusted(e.startFrame, e.lastFrame)) {
                r.untrustedEvents.push_back(e);
                continue;
            }
            r.events.push_back(e);
            size_t b = (size_t)(e.startFrame / (int64_t)rate);
            if (b < r.perSecond.size()) r.perSecond[b]++;
        }
        r.eventsTotal = (int64_t)r.events.size();
        int64_t longest = 0;
        auto clip = [&](int64_t s, int64_t len) {
            if (overlapsUntrusted(s, s + len - 1)) return;
            int64_t a = std::max(s, winStart);
            int64_t b = std::min(s + len, winEnd);
            if (b - a > longest) longest = b - a;
        };
        for (const auto& z : zeroRuns_) clip(z.first, z.second);
        if (zeroRun_ > 0) clip(zeroStart_, zeroRun_);
        r.longestSilenceMs = longest * 1000.0 / rate;
        return r;
    }

private:
    void endZeroRun() {
        if (zeroRun_ >= 2 && zeroRuns_.size() < 1000000) zeroRuns_.push_back({zeroStart_, zeroRun_});
        zeroRun_ = 0;
    }

    void frame(float l, float r) {
        int64_t n = frames_++;
        bool zero = (l == 0.0f && r == 0.0f);
        if (signalStart_ < 0) {
            if (zero) return;
            signalStart_ = n;
            prevL_ = l;
            return;
        }
        int64_t rel = n - signalStart_;
        if (zero) {
            if (zeroRun_ == 0) zeroStart_ = rel;
            ++zeroRun_;
        } else if (zeroRun_ > 0) {
            endZeroRun();
        }
        double d = (double)l - prevL_;
        prevL_ = l;
        if (!calibrated_) {
            calib_.push_back(d);
            if ((int)calib_.size() >= cfg_.calibFrames) {
                std::vector<double> v(calib_);
                std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
                double med = v[v.size() / 2];
                if (std::fabs(med) >= 4.0 * cfg_.epsilon) {
                    // Refine with the mean of the steps near the median: a
                    // quantized median is off by up to half an LSB, which the
                    // 4800-step wrap would amplify beyond the tolerance.
                    double sum = 0.0;
                    size_t cnt = 0;
                    for (double x : calib_) {
                        if (std::fabs(x - med) <= cfg_.tolerance * std::fabs(med) + cfg_.epsilon) {
                            sum += x;
                            ++cnt;
                        }
                    }
                    gain_ = (cnt ? sum / (double)cnt : med) / step_;
                    calibrated_ = true;
                }
                calib_.clear();
            }
            return;
        }
        double gs = gain_ * step_;
        double band = cfg_.tolerance * std::fabs(gs) + cfg_.epsilon;
        double wrap = gain_ * (step_ - 2.0 * cfg_.amp);
        bool normal = std::fabs(d - gs) <= band || std::fabs(d - wrap) <= band;
        bool silence = zero && zeroRun_ > cfg_.maxZeroRun;
        if (normal && !silence) return;
        if (haveEvent_ && rel - lastBad_ <= clusterFrames_) {
            AnalyzerEvent& e = events_.back();
            e.lastFrame = rel;
            e.badSteps++;
            if (zero) e.zeroFrames++;
        } else if (events_.size() < 2000000) {
            AnalyzerEvent e;
            e.startFrame = rel;
            e.lastFrame = rel;
            e.badSteps = 1;
            e.zeroFrames = zero ? 1 : 0;
            e.firstRatio = d / gs;
            events_.push_back(e);
            haveEvent_ = true;
        }
        lastBad_ = rel;
    }

    AnalyzerConfig cfg_;
    double step_ = 0.0;
    int64_t clusterFrames_ = 96;
    int64_t marginFrames_ = 960;
    int64_t frames_ = 0;
    int64_t signalStart_ = -1;
    double prevL_ = 0.0;
    bool calibrated_ = false;
    double gain_ = 0.0;
    std::vector<double> calib_;
    int64_t zeroRun_ = 0;
    int64_t zeroStart_ = 0;
    std::vector<std::pair<int64_t, int64_t>> zeroRuns_;
    std::vector<std::pair<int64_t, int64_t>> untrusted_;  // absolute [start, end)
    bool haveEvent_ = false;
    int64_t lastBad_ = 0;
    std::vector<AnalyzerEvent> events_;
};

// ---------------------------------------------------------------------------
// Loopback packet ingest (pure): flags, device position and QPC continuity
// ---------------------------------------------------------------------------

struct PacketInfo {
    uint32_t frames = 0;
    uint32_t flags = 0;       // AUDCLNT_BUFFERFLAGS_*
    uint64_t devpos = 0;      // frames
    uint64_t qpcpos = 0;      // 100 ns units
};

// Forward device-position steps this small are counted, not treated as loss:
// loopback loses whole packets (an engine period, hundreds of frames).
const uint64_t kDevposJitter = 8;

struct IngestStats {
    uint64_t packets = 0;
    uint64_t frames = 0;
    bool firstPacketDiscontinuity = false;
    uint64_t discontinuityFlags = 0;          // after the first packet
    std::vector<double> discontinuityTimesMs; // relative to signal start (-1 before)
    uint64_t silentFlags = 0;
    uint64_t silentFlagsAfterSignal = 0;
    uint64_t devposGaps = 0;
    uint64_t devposBacksteps = 0;
    uint64_t devposJitter = 0;                // forward steps of <= kDevposJitter frames
    bool devposUnavailable = false;
    uint64_t qpcGaps = 0;
    uint64_t lostFrames = 0;
    uint64_t untrustedMarks = 0;
};

class LoopbackIngest {
public:
    LoopbackIngest(StutterAnalyzer& a, double rate) : a_(a), rate_(rate) {
        st.discontinuityTimesMs.reserve(20);
    }

    // Silent packets pass nullptr; otherwise the frames arrive in up to two
    // contiguous interleaved-LR pieces (ring wrap).
    void packet(const PacketInfo& p, const float* lr1, size_t n1, const float* lr2, size_t n2) {
        bool first = st.packets == 0;
        st.packets++;
        st.frames += p.frames;
        bool untrusted = false;
        int64_t lost = 0;
        if (p.flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) {
            if (first) {
                st.firstPacketDiscontinuity = true;
            } else {
                st.discontinuityFlags++;
                untrusted = true;
                if (st.discontinuityTimesMs.size() < 20) {
                    int64_t s = a_.signalStartFrame();
                    st.discontinuityTimesMs.push_back(s >= 0 ? (a_.framesSeen() - s) * 1000.0 / rate_ : -1.0);
                }
            }
        }
        if (!first) {
            bool devOk = !st.devposUnavailable && !(p.devpos == 0 && expDev_ > 0);
            if (!devOk) st.devposUnavailable = true;
            if (devOk && p.devpos > expDev_ + kDevposJitter) {
                st.devposGaps++;
                lost = (int64_t)(p.devpos - expDev_);
                untrusted = true;
            } else if (devOk && p.devpos > expDev_) {
                st.devposJitter++;
            } else if (devOk && p.devpos < expDev_) {
                st.devposBacksteps++;
            } else if (!devOk && p.qpcpos != 0 && prevQpc_ != 0) {
                double expected = (double)prevQpc_ + prevFrames_ * 1e7 / rate_;
                double gap = (double)p.qpcpos - expected;  // 100 ns
                if (gap > 50000.0) {                       // more than 5 ms late
                    st.qpcGaps++;
                    lost = (int64_t)std::llround(gap * rate_ / 1e7);
                    untrusted = true;
                }
            }
        }
        const int64_t maxLost = (int64_t)(10.0 * rate_);
        if (lost > maxLost) lost = maxLost;
        if (untrusted) {
            int64_t lastGood = a_.framesSeen() - 1;
            if (lost > 0) {
                a_.feedGap(lost);
                st.lostFrames += (uint64_t)lost;
            }
            a_.markUntrusted(lastGood, a_.framesSeen());
            st.untrustedMarks++;
        }
        if ((p.flags & AUDCLNT_BUFFERFLAGS_SILENT) || !lr1) {
            st.silentFlags++;
            if (a_.signalStartFrame() >= 0) st.silentFlagsAfterSignal++;
            a_.feedSilence(p.frames);
        } else {
            a_.feed(lr1, n1);
            if (lr2 && n2) a_.feed(lr2, n2);
        }
        expDev_ = p.devpos + p.frames;
        prevQpc_ = p.qpcpos;
        prevFrames_ = p.frames;
    }

    IngestStats st;

private:
    StutterAnalyzer& a_;
    double rate_;
    uint64_t expDev_ = 0;
    uint64_t prevQpc_ = 0;
    uint32_t prevFrames_ = 0;
};

// ---------------------------------------------------------------------------
// Single-producer / single-consumer packet ring (preallocated, pre-touched)
// ---------------------------------------------------------------------------

class PacketRing {
public:
    PacketRing(uint64_t capFramesPow2, uint64_t capHdrPow2)
        : capFrames_(capFramesPow2), capHdr_(capHdrPow2),
          samples_((size_t)capFramesPow2 * 2, 0.0f), hdr_((size_t)capHdrPow2) {}

    // Producer.  write(i, l, r) fills frame i of the packet.  Returns false
    // (and stores nothing) when the ring is full.
    template <typename F>
    bool push(const PacketInfo& p, bool silent, F write) {
        uint64_t hw = hdrW_.load(std::memory_order_relaxed);
        if (hw - hdrR_.load(std::memory_order_acquire) >= capHdr_) return false;
        uint64_t sw = sampleW_.load(std::memory_order_relaxed);
        if (!silent) {
            if (sw + p.frames - sampleR_.load(std::memory_order_acquire) > capFrames_) return false;
            for (uint32_t i = 0; i < p.frames; ++i) {
                size_t k = (size_t)((sw + i) & (capFrames_ - 1));
                write(i, samples_[2 * k], samples_[2 * k + 1]);
            }
            sampleW_.store(sw + p.frames, std::memory_order_release);
        }
        PacketInfo q = p;
        if (silent) q.flags |= AUDCLNT_BUFFERFLAGS_SILENT;
        hdr_[(size_t)(hw & (capHdr_ - 1))] = q;
        hdrW_.store(hw + 1, std::memory_order_release);
        return true;
    }

    // Consumer.  on(p, lr1, n1, lr2, n2); returns packets drained.
    template <typename F>
    size_t drain(F on) {
        size_t n = 0;
        for (;;) {
            uint64_t hr = hdrR_.load(std::memory_order_relaxed);
            if (hr == hdrW_.load(std::memory_order_acquire)) break;
            PacketInfo p = hdr_[(size_t)(hr & (capHdr_ - 1))];
            if (p.flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                on(p, (const float*)nullptr, (size_t)0, (const float*)nullptr, (size_t)0);
            } else {
                uint64_t sr = sampleR_.load(std::memory_order_relaxed);
                size_t k = (size_t)(sr & (capFrames_ - 1));
                size_t n1 = std::min((size_t)p.frames, (size_t)(capFrames_ - k));
                size_t n2 = p.frames - n1;
                on(p, &samples_[2 * k], n1, n2 ? &samples_[0] : (const float*)nullptr, n2);
                sampleR_.store(sr + p.frames, std::memory_order_release);
            }
            hdrR_.store(hr + 1, std::memory_order_release);
            ++n;
        }
        return n;
    }

private:
    uint64_t capFrames_, capHdr_;
    std::vector<float> samples_;
    std::vector<PacketInfo> hdr_;
    std::atomic<uint64_t> sampleW_{0}, sampleR_{0}, hdrW_{0}, hdrR_{0};
};

// Signal generator shared by the render thread and the self-test.
inline void rampSample(uint64_t phase, double amp, float& l, float& r) {
    uint64_t pl = phase % kRampFrames;
    uint64_t pr = (phase + kRampFrames / 2) % kRampFrames;
    l = (float)(-amp + 2.0 * amp * (double)pl / kRampFrames);
    r = (float)(-amp + 2.0 * amp * (double)pr / kRampFrames);
}

// Signed estimate of frames skipped (+) or repeated (-) for a step event.
inline long long jumpFrames(double ratio) {
    long long j = std::llround(ratio) - 1;
    j %= kRampFrames;
    if (j > kRampFrames / 2) j -= kRampFrames;
    if (j <= -kRampFrames / 2) j += kRampFrames;
    return j;
}

const char* verdictOf(bool valid, bool complete, int64_t events, uint64_t starvations, double trusted) {
    if (starvations > 0) return "fail";
    if (valid && events > 0) return "fail";
    if (valid && complete && trusted >= 0.98) return "pass";
    return "inconclusive";
}

// ---------------------------------------------------------------------------
// JSON helpers
// ---------------------------------------------------------------------------

std::string jsonEscape(const std::string& s) {
    std::string o;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o;
}

std::string toUtf8(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

std::string fmtD(double v, int prec = 3) {
    if (!std::isfinite(v)) return "null";
    char b[64];
    snprintf(b, sizeof b, "%.*f", prec, v);
    return b;
}

std::string eventsJson(const std::vector<AnalyzerEvent>& ev, double rate, size_t maxN) {
    std::string j = "[";
    for (size_t i = 0; i < ev.size() && i < maxN; ++i) {
        const AnalyzerEvent& e = ev[i];
        if (i) j += ",";
        j += "{\"t_ms\":" + fmtD(e.startFrame * 1000.0 / rate);
        j += ",\"dur_ms\":" + fmtD((e.lastFrame - e.startFrame) * 1000.0 / rate);
        j += ",\"bad_steps\":" + std::to_string(e.badSteps);
        j += ",\"zero_frames\":" + std::to_string(e.zeroFrames);
        if (e.zeroFrames > 0) j += ",\"kind\":\"silence\"";
        else j += ",\"kind\":\"jump\",\"jump_frames\":" + std::to_string(jumpFrames(e.firstRatio));
        j += "}";
    }
    return j + "]";
}

std::string windowsJson(const std::vector<Window>& w, double rate, size_t maxN) {
    std::string j = "[";
    for (size_t i = 0; i < w.size() && i < maxN; ++i) {
        if (i) j += ",";
        j += "{\"t_ms\":" + fmtD(w[i].start * 1000.0 / rate) + ",\"dur_ms\":" + fmtD(w[i].frames * 1000.0 / rate) + "}";
    }
    return j + "]";
}

// ---------------------------------------------------------------------------
// Self-test
// ---------------------------------------------------------------------------

struct Injected { int64_t frame; const char* what; };

// Build a synthetic loopback stream: 250 ms of leading silence, then the ramp
// at `gain` with optional faults.  Returns interleaved LR; frames in `faults`
// are relative to the signal start.
std::vector<float> buildStream(double amp, double gain, double seconds, bool withFaults,
                               bool earlyFault, std::vector<Injected>& faults) {
    const int64_t rate = 48000;
    std::vector<float> s;
    s.reserve((size_t)((seconds + 1.0) * rate * 2));
    for (int i = 0; i < rate / 4; ++i) { s.push_back(0.0f); s.push_back(0.0f); }
    const int64_t gapAt = 2 * rate + 1234;
    const int64_t repAt = 3 * rate + 2001;
    const int64_t skipAt = 4 * rate + 3333;
    const int64_t earlyAt = rate / 5;  // 200 ms: inside the ignored start-up
    const int64_t total = (int64_t)(seconds * rate);
    uint64_t p = 0;
    int64_t o = 0;  // output frames since signal start
    auto put = [&](uint64_t phase) {
        float l, r;
        rampSample(phase, amp, l, r);
        s.push_back((float)(gain * l));
        s.push_back((float)(gain * r));
        ++o;
    };
    while (o < total) {
        if (earlyFault && o == earlyAt) {
            for (int i = 0; i < 480; ++i) { s.push_back(0.0f); s.push_back(0.0f); ++o; }
            continue;
        }
        if (withFaults && o == gapAt) {
            faults.push_back({o, "480-frame zero gap"});
            for (int i = 0; i < 480; ++i) { s.push_back(0.0f); s.push_back(0.0f); ++o; }
            continue;
        }
        if (withFaults && o == repAt) {
            faults.push_back({o, "repeated 256-frame block"});
            for (int i = 0; i < 256; ++i) put(p + i);
            for (int i = 0; i < 256; ++i) put(p + i);
            p += 256;
            continue;
        }
        if (withFaults && o == skipAt) {
            faults.push_back({o, "skipped 300-frame block"});
            p += 300;
        }
        put(p++);
    }
    return s;
}

void quantize24(std::vector<float>& s) {
    for (float& v : s) {
        double x = (double)std::llround((double)v * 8388607.0);
        v = (float)(x / 8388608.0);
    }
}

bool runSelftest() {
    bool ok = true;
    const double rate = 48000.0;
    auto check = [&](bool c, const std::string& msg) {
        printf("  [%s] %s\n", c ? "ok" : "FAIL", msg.c_str());
        if (!c) ok = false;
    };
    auto analyze = [&](const std::vector<float>& s, double eps, bool chunked) {
        AnalyzerConfig cfg;
        cfg.epsilon = eps;
        StutterAnalyzer a(cfg);
        size_t frames = s.size() / 2, pos = 0;
        uint32_t lcg = 12345;
        while (pos < frames) {
            size_t n = frames - pos;
            if (chunked) {
                lcg = lcg * 1664525u + 1013904223u;
                n = std::min(n, (size_t)(1 + (lcg >> 8) % 1000));
            }
            a.feed(&s[2 * pos], n);
            pos += n;
        }
        return a.finish();
    };
    auto caseFaults = [&](const char* name, bool q24, bool chunked) {
        printf("case %s\n", name);
        std::vector<Injected> faults;
        std::vector<float> s = buildStream(0.03, 0.5, 16.0, true, false, faults);
        double eps = 1e-8;
        if (q24) { quantize24(s); eps = 1.01 / 8388608.0; }
        AnalyzerResult r = analyze(s, eps, chunked);
        check(r.valid, "analysis valid" + (r.reason.empty() ? std::string() : " (" + r.reason + ")"));
        check(std::fabs(r.gain - 0.5) < 0.005, "gain " + fmtD(r.gain, 4) + " ~ 0.5");
        check(r.eventsTotal == 3, "events_total " + std::to_string(r.eventsTotal) + " == 3");
        for (const Injected& f : faults) {
            bool found = false;
            for (const AnalyzerEvent& e : r.events) {
                // The repeat is detected where the second copy starts.
                int64_t expect = f.frame + (std::strstr(f.what, "repeated") ? 256 : 0);
                if (std::llabs(e.startFrame - expect) <= 48) found = true;
            }
            check(found, std::string(f.what) + " at " + fmtD(f.frame * 1000.0 / rate, 1) + " ms detected");
        }
        int64_t clean = 0;
        for (const AnalyzerEvent& e : r.events)
            if (e.startFrame >= 5 * 48000 && e.startFrame < 15 * 48000) ++clean;
        check(clean == 0, "clean 10 s stretch (5..15 s): " + std::to_string(clean) + " events");
        check(r.longestSilenceMs > 9.9 && r.longestSilenceMs < 10.1,
              "longest silence " + fmtD(r.longestSilenceMs) + " ms ~ 10 ms");
        std::string v = verdictOf(r.valid, true, r.eventsTotal, 0, r.trustedFraction);
        check(v == "fail", "verdict " + v + " == fail");
        printf("  events: %s\n", eventsJson(r.events, rate, 20).c_str());
    };
    caseFaults("A: float, gain 0.5, 3 faults, random chunks", false, true);
    caseFaults("B: 24-bit quantized, gain 0.5, 3 faults", true, false);
    {
        printf("case C: clean 20 s, one gap inside the ignored first 500 ms\n");
        std::vector<Injected> faults;
        std::vector<float> s = buildStream(0.03, 0.5, 20.0, false, true, faults);
        AnalyzerResult r = analyze(s, 1e-8, false);
        check(r.valid, "analysis valid");
        check(r.eventsTotal == 0, "events_total " + std::to_string(r.eventsTotal) + " == 0");
        check(r.longestSilenceMs == 0.0, "longest silence " + fmtD(r.longestSilenceMs) + " ms == 0");
        std::string v = verdictOf(r.valid, true, r.eventsTotal, 0, r.trustedFraction);
        check(v == "pass", "verdict " + v + " == pass");
    }
    {
        printf("case D: all-zero stream\n");
        std::vector<float> s(48000 * 2 * 2, 0.0f);
        AnalyzerResult r = analyze(s, 1e-8, false);
        check(!r.valid && !r.signalSeen, "reported invalid: " + r.reason);
        std::string v = verdictOf(r.valid, true, r.eventsTotal, 0, r.trustedFraction);
        check(v == "inconclusive", "verdict " + v + " == inconclusive");
    }
    // Capture-loss cases: a clean 16 s stream cut into 480-frame packets and
    // pushed through a small ring (forces wrap-around) into the ingest.
    auto caseLoss = [&](const char* name, int dropPackets, bool flag, bool devposValid,
                        int64_t expLost, bool expFlag) {
        printf("case %s\n", name);
        std::vector<Injected> none;
        std::vector<float> s = buildStream(0.03, 0.5, 16.0, false, false, none);
        AnalyzerConfig cfg;
        StutterAnalyzer a(cfg);
        LoopbackIngest ing(a, rate);
        PacketRing ring(4096, 64);
        const uint32_t pf = 480;
        const size_t packets = s.size() / 2 / pf;
        const size_t dropAt = 25 + 600;  // 250 ms lead + 6 s
        bool flagNext = false;
        auto sink = [&](const PacketInfo& p, const float* a1, size_t n1, const float* a2, size_t n2) {
            ing.packet(p, a1, n1, a2, n2);
        };
        for (size_t k = 0; k < packets; ++k) {
            if (k >= dropAt && k < dropAt + (size_t)dropPackets) { flagNext = flag; continue; }
            PacketInfo p;
            p.frames = pf;
            p.devpos = devposValid ? (uint64_t)k * pf : 0;
            p.qpcpos = 10000000ull + (uint64_t)k * pf * 10000000ull / 48000ull;
            if (k == 0) p.flags |= AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY;
            if (flagNext) { p.flags |= AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY; flagNext = false; }
            const float* src = &s[2 * k * pf];
            bool pushed = ring.push(p, false, [&](uint32_t i, float& l, float& r) {
                l = src[2 * i];
                r = src[2 * i + 1];
            });
            if (!pushed) { check(false, "ring push"); break; }
            if (k % 3 == 2) ring.drain(sink);
        }
        ring.drain(sink);
        AnalyzerResult r = a.finish();
        const IngestStats& st = ing.st;
        check(r.valid, "analysis valid" + (r.reason.empty() ? std::string() : " (" + r.reason + ")"));
        check(st.firstPacketDiscontinuity, "first-packet discontinuity ignored");
        check(st.discontinuityFlags == (expFlag ? 1u : 0u),
              "discontinuity flags " + std::to_string(st.discontinuityFlags));
        check((int64_t)st.lostFrames == expLost, "lost frames " + std::to_string(st.lostFrames) +
                                                     " == " + std::to_string(expLost));
        check(r.eventsTotal == 0, "events_total " + std::to_string(r.eventsTotal) + " == 0");
        check(r.untrustedEvents.size() == 1,
              "events_in_untrusted " + std::to_string(r.untrustedEvents.size()) + " == 1");
        check(r.untrustedWindows.size() == 1,
              "untrusted windows " + std::to_string(r.untrustedWindows.size()) + " == 1");
        double expMs = expLost * 1000.0 / rate + 2.0 * cfg.untrustedMarginMs;
        check(std::fabs(r.untrustedMs - expMs) < 0.1,
              "untrusted_ms_total " + fmtD(r.untrustedMs) + " ~ " + fmtD(expMs));
        check(r.trustedFraction >= 0.98, "trusted_fraction " + fmtD(r.trustedFraction, 5) + " >= 0.98");
        std::string v = verdictOf(r.valid, true, r.eventsTotal, 0, r.trustedFraction);
        check(v == "pass", "verdict " + v + " == pass");
        printf("  untrusted_windows: %s\n", windowsJson(r.untrustedWindows, rate, 20).c_str());
        printf("  untrusted events: %s\n", eventsJson(r.untrustedEvents, rate, 20).c_str());
    };
    caseLoss("E: capture loss, 4 x 480 frames dropped + DATA_DISCONTINUITY", 4, true, true, 1920, true);
    caseLoss("F: capture loss, 2 x 480 frames, device-position gap only", 2, false, true, 960, false);
    caseLoss("G: capture loss, 4 x 480 frames, QPC gap only (no device position)", 4, false, false, 1920, false);
    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok;
}

// ---------------------------------------------------------------------------
// Sample formats
// ---------------------------------------------------------------------------

enum class Kind { F32, I16, I24, I32 };

struct SampleFormat {
    Kind kind = Kind::F32;
    int channels = 0;
    int blockAlign = 0;
    int bits = 0;        // container bits
    int validBits = 0;
    int rate = 0;
    std::string describe() const {
        const char* k = kind == Kind::F32 ? "float" : "int";
        char b[128];
        snprintf(b, sizeof b, "%s%d/%d %d Hz %d ch", k, bits, validBits, rate, channels);
        return b;
    }
    double lsb() const {  // quantization step in [-1,1) units
        return kind == Kind::F32 ? 0.0 : std::ldexp(1.0, -(validBits - 1));
    }
};

bool parseFormat(const WAVEFORMATEX* wf, SampleFormat& f, std::string& err) {
    bool isFloat = false, isPcm = false;
    f.validBits = wf->wBitsPerSample;
    if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) isFloat = true;
    else if (wf->wFormatTag == WAVE_FORMAT_PCM) isPcm = true;
    else if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) {
        const WAVEFORMATEXTENSIBLE* x = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
        if (IsEqualGUID(x->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) isFloat = true;
        else if (IsEqualGUID(x->SubFormat, KSDATAFORMAT_SUBTYPE_PCM)) isPcm = true;
        if (x->Samples.wValidBitsPerSample) f.validBits = x->Samples.wValidBitsPerSample;
    }
    f.channels = wf->nChannels;
    f.blockAlign = wf->nBlockAlign;
    f.bits = wf->wBitsPerSample;
    f.rate = (int)wf->nSamplesPerSec;
    if (f.channels < 2) { err = "mix format has fewer than 2 channels"; return false; }
    if (f.blockAlign != f.channels * f.bits / 8) { err = "unexpected block align"; return false; }
    if (isFloat && f.bits == 32) { f.kind = Kind::F32; return true; }
    if (isPcm && f.bits == 16) { f.kind = Kind::I16; return true; }
    if (isPcm && f.bits == 24) { f.kind = Kind::I24; return true; }
    if (isPcm && f.bits == 32) { f.kind = Kind::I32; return true; }
    char b[160];
    snprintf(b, sizeof b, "unsupported mix format: tag 0x%04x, %d-bit container, %d valid bits",
             wf->wFormatTag, f.bits, f.validBits);
    err = b;
    return false;
}

inline int32_t clampRound(double v, double scale, double lo, double hi) {
    double x = std::floor(v * scale + 0.5);
    if (x < lo) x = lo;
    if (x > hi) x = hi;
    return (int32_t)x;
}

void writeSample(BYTE* p, const SampleFormat& f, float v) {
    switch (f.kind) {
    case Kind::F32: memcpy(p, &v, 4); break;
    case Kind::I16: {
        int16_t s = (int16_t)clampRound(v, 32767.0, -32768.0, 32767.0);
        memcpy(p, &s, 2);
        break;
    }
    case Kind::I24: {
        int32_t s = clampRound(v, 8388607.0, -8388608.0, 8388607.0);
        p[0] = (BYTE)(s & 0xff); p[1] = (BYTE)((s >> 8) & 0xff); p[2] = (BYTE)((s >> 16) & 0xff);
        break;
    }
    case Kind::I32: {
        // Left-justified: valid bits occupy the top of the container.
        double scale = std::ldexp(1.0, f.validBits - 1) - 1.0;
        int32_t s = clampRound(v, scale, -scale - 1.0, scale);
        int32_t w = (int32_t)((uint32_t)s << (32 - f.validBits));
        memcpy(p, &w, 4);
        break;
    }
    }
}

float readSample(const BYTE* p, const SampleFormat& f) {
    switch (f.kind) {
    case Kind::F32: { float v; memcpy(&v, p, 4); return v; }
    case Kind::I16: { int16_t s; memcpy(&s, p, 2); return (float)(s / 32768.0); }
    case Kind::I24: {
        int32_t s = (int32_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16));
        if (s & 0x800000) s -= 0x1000000;
        return (float)(s / 8388608.0);
    }
    case Kind::I32: { int32_t s; memcpy(&s, p, 4); return (float)(s / 2147483648.0); }
    }
    return 0.0f;
}

void writeFrames(BYTE* dst, UINT32 frames, const SampleFormat& f, uint64_t& phase, double amp) {
    int bps = f.bits / 8;
    for (UINT32 i = 0; i < frames; ++i) {
        float l, r;
        rampSample(phase++, amp, l, r);
        BYTE* fr = dst + (size_t)i * f.blockAlign;
        writeSample(fr, f, l);
        writeSample(fr + bps, f, r);
        for (int c = 2; c < f.channels; ++c) writeSample(fr + c * bps, f, 0.0f);
    }
}

// ---------------------------------------------------------------------------
// Device / runtime
// ---------------------------------------------------------------------------

// PKEY_Device_FriendlyName, defined locally so no GUID library is needed.
const PROPERTYKEY kFriendlyName = {
    {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

std::wstring friendlyName(IMMDevice* d) {
    ComPtr<IPropertyStore> ps;
    std::wstring n;
    if (FAILED(d->OpenPropertyStore(STGM_READ, &ps))) return n;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(ps->GetValue(kFriendlyName, &v)) && v.vt == VT_LPWSTR && v.pwszVal) n = v.pwszVal;
    PropVariantClear(&v);
    return n;
}

std::wstring lower(std::wstring s) {
    for (wchar_t& c : s) c = (wchar_t)towlower(c);
    return s;
}

struct Options {
    std::string mode = "chrome";
    double seconds = 60.0;
    double amp = 0.03;
    std::wstring device;
    bool legacy = false;
    bool list = false;
    bool selftest = false;
};

const double kCapturePollMs = 2.0;
const REFERENCE_TIME kLoopbackBuffer = 20000000;  // 2 s

HANDLE makeTimer() {
    HANDLE t = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                      TIMER_ALL_ACCESS);
    if (!t) t = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    return t;
}

void timerWait(HANDLE t, double ms) {
    LARGE_INTEGER due;
    due.QuadPart = -(LONGLONG)(ms * 10000.0);
    if (t && SetWaitableTimer(t, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(t, 1000);
    else Sleep((DWORD)std::max(1.0, ms));
}

double qpcMs(LONGLONG a, LONGLONG b, LONGLONG freq) { return (double)(b - a) * 1000.0 / (double)freq; }

struct RenderStats {
    uint64_t events = 0;
    uint64_t starvations = 0;          // padding 0 at a wake after the first one: the client ran dry
    uint64_t startStarvations = 0;     // padding 0 at the FIRST wake after Start (not in the verdict, see below)
    uint64_t prerollFrames = 0;        // frames queued before Start
    std::vector<double> starvationTimesMs;
    double maxIntervalMs = 0.0;
    double meanIntervalMs = 0.0;
    uint64_t lateEvents = 0;      // interval > 1.5 x nominal
    uint64_t eventTimeouts = 0;
    uint64_t getBufferFailures = 0;
    uint64_t framesWritten = 0;
    bool mmcss = false;
    HRESULT error = S_OK;
};

struct CaptureStats {
    uint64_t getBufferFailures = 0;
    uint64_t ringOverflows = 0;
    uint64_t maxPacketsPerWake = 0;
    bool mmcss = false;
    bool mmcssHigh = false;
    HRESULT error = S_OK;
};

std::atomic<bool> gStopRender{false};
std::atomic<bool> gStopCapture{false};
std::atomic<bool> gCaptureReady{false};
std::atomic<bool> gCaptureDone{false};

void renderThread(IAudioClient* client, IAudioRenderClient* rc, HANDLE ev, bool eventMode,
                  double pollMs, double nominalMs, UINT32 bufferFrames, const SampleFormat& fmt,
                  double amp, RenderStats& st) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD taskIdx = 0;
    HANDLE mm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIdx);
    st.mmcss = mm != nullptr;
    HANDLE timer = eventMode ? nullptr : makeTimer();
    uint64_t phase = 0;
    LARGE_INTEGER freq, t0, prev, now;
    QueryPerformanceFrequency(&freq);
    BYTE* data = nullptr;
    HRESULT hr = rc->GetBuffer(bufferFrames, &data);
    if (SUCCEEDED(hr)) {
        writeFrames(data, bufferFrames, fmt, phase, amp);
        rc->ReleaseBuffer(bufferFrames, 0);
        st.framesWritten += bufferFrames;
        st.prerollFrames = bufferFrames;
    } else {
        st.getBufferFailures++;
    }
    hr = client->Start();
    if (FAILED(hr)) { st.error = hr; goto done; }
    QueryPerformanceCounter(&t0);
    prev = t0;
    {
        double sumMs = 0.0;
        while (!gStopRender.load()) {
            if (eventMode) {
                DWORD w = WaitForSingleObject(ev, 2000);
                if (gStopRender.load()) break;
                if (w != WAIT_OBJECT_0) { st.eventTimeouts++; continue; }
            } else {
                timerWait(timer, pollMs);
                if (gStopRender.load()) break;
            }
            QueryPerformanceCounter(&now);
            st.events++;
            if (st.events > 1) {
                double iv = qpcMs(prev.QuadPart, now.QuadPart, freq.QuadPart);
                sumMs += iv;
                if (iv > st.maxIntervalMs) st.maxIntervalMs = iv;
                if (iv > 1.5 * nominalMs) st.lateEvents++;
                st.meanIntervalMs = sumMs / (double)(st.events - 1);
            }
            prev = now;
            UINT32 pad = 0;
            hr = client->GetCurrentPadding(&pad);
            if (FAILED(hr)) { st.error = hr; break; }
            if (pad == 0 && st.events == 1) {
                /* The whole buffer was queued before Start, as IAudioClient::Start asks ("clients should not call
                 * Start until the audio engine has been initially loaded with data"); padding 0 at the first wake
                 * means the engine took the entire pre-roll into its first pass (EXP2754 / EXP2756: t = 0.0 ms on
                 * 0.1.12.10 and 0.1.12.11, no gap in the loopback).  Counted apart, not a client starvation. */
                st.startStarvations++;
            } else if (pad == 0) {
                st.starvations++;
                if (st.starvationTimesMs.size() < 20)
                    st.starvationTimesMs.push_back(qpcMs(t0.QuadPart, now.QuadPart, freq.QuadPart));
            }
            UINT32 avail = bufferFrames - pad;
            if (avail == 0) continue;
            hr = rc->GetBuffer(avail, &data);
            if (FAILED(hr)) {
                st.getBufferFailures++;
                if (hr == AUDCLNT_E_DEVICE_INVALIDATED) { st.error = hr; break; }
                continue;
            }
            writeFrames(data, avail, fmt, phase, amp);
            rc->ReleaseBuffer(avail, 0);
            st.framesWritten += avail;
        }
    }
    client->Stop();
done:
    if (timer) CloseHandle(timer);
    if (mm) AvRevertMmThreadCharacteristics(mm);
    CoUninitialize();
}

// Capture: no allocation, no analysis.  Converts each packet straight into the
// preallocated ring; the analyzer thread does the rest.
void captureThread(IAudioClient* client, IAudioCaptureClient* cc, const SampleFormat& fmt,
                   PacketRing& ring, CaptureStats& st) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD taskIdx = 0;
    HANDLE mm = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIdx);
    st.mmcss = mm != nullptr;
    if (mm) st.mmcssHigh = AvSetMmThreadPriority(mm, AVRT_PRIORITY_HIGH) != FALSE;
    HANDLE timer = makeTimer();
    HRESULT hr = client->Start();
    if (FAILED(hr)) st.error = hr;
    gCaptureReady.store(true);
    const int bps = fmt.bits / 8;
    while (SUCCEEDED(st.error) && !gStopCapture.load()) {
        timerWait(timer, kCapturePollMs);
        uint64_t perWake = 0;
        for (;;) {
            UINT32 next = 0;
            hr = cc->GetNextPacketSize(&next);
            if (FAILED(hr)) { st.error = hr; break; }
            if (next == 0) break;
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            UINT64 devpos = 0, qpcpos = 0;
            hr = cc->GetBuffer(&data, &frames, &flags, &devpos, &qpcpos);
            if (FAILED(hr)) { st.getBufferFailures++; break; }
            PacketInfo p;
            p.frames = frames;
            p.flags = flags;
            p.devpos = devpos;
            p.qpcpos = qpcpos;
            bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr;
            bool pushed = ring.push(p, silent, [&](uint32_t i, float& l, float& r) {
                const BYTE* fr = data + (size_t)i * fmt.blockAlign;
                l = readSample(fr, fmt);
                r = readSample(fr + bps, fmt);
            });
            // A dropped packet shows up downstream as a device-position gap.
            if (!pushed) st.ringOverflows++;
            cc->ReleaseBuffer(frames);
            ++perWake;
        }
        if (perWake > st.maxPacketsPerWake) st.maxPacketsPerWake = perWake;
    }
    client->Stop();
    gCaptureDone.store(true);
    if (timer) CloseHandle(timer);
    if (mm) AvRevertMmThreadCharacteristics(mm);
    CoUninitialize();
}

void analyzerThread(PacketRing& ring, LoopbackIngest& ing) {
    auto sink = [&](const PacketInfo& p, const float* a1, size_t n1, const float* a2, size_t n2) {
        ing.packet(p, a1, n1, a2, n2);
    };
    for (;;) {
        bool done = gCaptureDone.load();
        size_t n = ring.drain(sink);
        if (n == 0) {
            if (done) break;
            Sleep(5);
        }
    }
}

std::string hrStr(HRESULT hr) {
    char b[32];
    snprintf(b, sizeof b, "0x%08lx", (unsigned long)hr);
    return b;
}

int setupError(const std::string& what, HRESULT hr) {
    fprintf(stderr, "setup error: %s (hr=%s)\n", what.c_str(), hrStr(hr).c_str());
    return 2;
}

void usage() {
    fprintf(stderr,
            "usage: wasapi-glitch.exe [--mode chrome|deep] [--seconds N] [--device <name substring>]\n"
            "                         [--amp A] [--legacy] [--list] [--selftest]\n"
            "  --mode chrome  event-driven shared stream, engine default period (default)\n"
            "  --mode deep    200 ms buffer polled every 20 ms\n"
            "  --legacy       chrome mode via IAudioClient::Initialize (10 ms) instead of IAudioClient3\n"
            "  --list         list active render endpoints and exit\n"
            "  --selftest     analyzer self-test, no audio device\n");
}

bool parseArgs(int argc, wchar_t** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        auto need = [&]() -> const wchar_t* { return (i + 1 < argc) ? argv[++i] : nullptr; };
        if (a == L"--mode") {
            const wchar_t* v = need();
            if (!v) return false;
            std::wstring m = v;
            if (m == L"chrome") o.mode = "chrome";
            else if (m == L"deep") o.mode = "deep";
            else return false;
        } else if (a == L"--seconds") {
            const wchar_t* v = need();
            if (!v) return false;
            o.seconds = _wtof(v);
            if (!(o.seconds >= 1.0)) return false;
        } else if (a == L"--amp") {
            const wchar_t* v = need();
            if (!v) return false;
            o.amp = _wtof(v);
            if (!(o.amp > 0.0 && o.amp <= 1.0)) return false;
        } else if (a == L"--device") {
            const wchar_t* v = need();
            if (!v) return false;
            o.device = v;
        } else if (a == L"--legacy") o.legacy = true;
        else if (a == L"--list") o.list = true;
        else if (a == L"--selftest") o.selftest = true;
        else return false;
    }
    return true;
}

int run(const Options& o) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) return setupError("CoInitializeEx", hr);
    ComPtr<IMMDeviceEnumerator> en;
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en));
    if (FAILED(hr)) return setupError("MMDeviceEnumerator", hr);

    ComPtr<IMMDevice> dev;
    if (o.list || !o.device.empty()) {
        ComPtr<IMMDeviceCollection> col;
        hr = en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col);
        if (FAILED(hr)) return setupError("EnumAudioEndpoints", hr);
        UINT n = 0;
        col->GetCount(&n);
        std::wstring want = lower(o.device);
        for (UINT i = 0; i < n; ++i) {
            ComPtr<IMMDevice> d;
            if (FAILED(col->Item(i, &d))) continue;
            std::wstring name = friendlyName(d.Get());
            if (o.list) printf("%u: %s\n", i, toUtf8(name).c_str());
            else if (!dev && lower(name).find(want) != std::wstring::npos) dev = d;
        }
        if (o.list) return 0;
        if (!dev) return setupError("no active render endpoint matches --device", E_INVALIDARG);
    } else {
        hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
        if (FAILED(hr)) return setupError("GetDefaultAudioEndpoint", hr);
    }
    std::string devName = toUtf8(friendlyName(dev.Get()));

    fprintf(stderr, "WARNING: plays a sawtooth test signal (amp %.3f) on \"%s\"; nobody should wear "
                    "headphones during the measurement.\n", o.amp, devName.c_str());

    // --- render client
    const bool chrome = o.mode == "chrome";
    ComPtr<IAudioClient> rcl;
    WAVEFORMATEX* mix = nullptr;
    std::string initPath;
    UINT32 periodFrames = 0;
    if (chrome && !o.legacy) {
        ComPtr<IAudioClient3> c3;
        if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient3), CLSCTX_ALL, nullptr, (void**)c3.GetAddressOf()))) {
            WAVEFORMATEX* m = nullptr;
            UINT32 def = 0, fund = 0, mn = 0, mx = 0;
            if (SUCCEEDED(c3->GetMixFormat(&m)) &&
                SUCCEEDED(c3->GetSharedModeEnginePeriod(m, &def, &fund, &mn, &mx)) &&
                SUCCEEDED(c3->InitializeSharedAudioStream(AUDCLNT_STREAMFLAGS_EVENTCALLBACK, def, m, nullptr))) {
                rcl = c3;
                mix = m;
                periodFrames = def;
                initPath = "IAudioClient3::InitializeSharedAudioStream";
            } else if (m) {
                CoTaskMemFree(m);
            }
        }
    }
    if (!rcl) {
        hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)rcl.GetAddressOf());
        if (FAILED(hr)) return setupError("Activate IAudioClient (render)", hr);
        hr = rcl->GetMixFormat(&mix);
        if (FAILED(hr)) return setupError("GetMixFormat", hr);
        REFERENCE_TIME dur = chrome ? 100000 : 2000000;  // 10 ms : 200 ms
        DWORD flags = chrome ? AUDCLNT_STREAMFLAGS_EVENTCALLBACK : 0;
        hr = rcl->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, dur, 0, mix, nullptr);
        if (FAILED(hr)) return setupError("IAudioClient::Initialize (render)", hr);
        initPath = chrome ? "IAudioClient::Initialize(event, 10 ms)" : "IAudioClient::Initialize(200 ms)";
        REFERENCE_TIME defP = 0, minP = 0;
        if (SUCCEEDED(rcl->GetDevicePeriod(&defP, &minP)))
            periodFrames = (UINT32)((defP * (LONGLONG)mix->nSamplesPerSec + 5000000) / 10000000);
    }
    SampleFormat fmt;
    std::string ferr;
    if (!parseFormat(mix, fmt, ferr)) return setupError(ferr, E_FAIL);
    UINT32 bufferFrames = 0;
    hr = rcl->GetBufferSize(&bufferFrames);
    if (FAILED(hr)) return setupError("GetBufferSize", hr);
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (chrome) {
        hr = rcl->SetEventHandle(ev);
        if (FAILED(hr)) return setupError("SetEventHandle", hr);
    }
    ComPtr<IAudioRenderClient> rc;
    hr = rcl->GetService(IID_PPV_ARGS(&rc));
    if (FAILED(hr)) return setupError("GetService IAudioRenderClient", hr);

    // --- loopback capture client
    ComPtr<IAudioClient> ccl;
    hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)ccl.GetAddressOf());
    if (FAILED(hr)) return setupError("Activate IAudioClient (loopback)", hr);
    WAVEFORMATEX* cmix = nullptr;
    hr = ccl->GetMixFormat(&cmix);
    if (FAILED(hr)) return setupError("GetMixFormat (loopback)", hr);
    SampleFormat cfmt;
    if (!parseFormat(cmix, cfmt, ferr)) return setupError("loopback: " + ferr, E_FAIL);
    hr = ccl->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, kLoopbackBuffer, 0, cmix, nullptr);
    if (FAILED(hr)) return setupError("IAudioClient::Initialize (loopback)", hr);
    UINT32 loopbackBufferFrames = 0;
    ccl->GetBufferSize(&loopbackBufferFrames);
    ComPtr<IAudioCaptureClient> cc;
    hr = ccl->GetService(IID_PPV_ARGS(&cc));
    if (FAILED(hr)) return setupError("GetService IAudioCaptureClient", hr);

    AnalyzerConfig acfg;
    acfg.sampleRate = cfmt.rate;
    acfg.amp = o.amp;
    acfg.epsilon = cfmt.kind == Kind::F32 ? 1e-8 : 1.01 * cfmt.lsb();
    StutterAnalyzer an(acfg);
    LoopbackIngest ing(an, cfmt.rate);
    // 2^20 frames (~21.8 s at 48 kHz, 8 MiB) and 64 Ki packet headers; both
    // vectors are value-initialized (touched) here, before any stream starts.
    PacketRing ring(1u << 20, 1u << 16);

    double nominalMs = chrome ? periodFrames * 1000.0 / fmt.rate : 20.0;
    fprintf(stderr, "device \"%s\", %s, %s, period %u frames, buffer %u frames, loopback buffer %u frames, %g s\n",
            devName.c_str(), fmt.describe().c_str(), initPath.c_str(), periodFrames, bufferFrames,
            loopbackBufferFrames, o.seconds);

    RenderStats rst;
    CaptureStats cst;
    std::thread ana(analyzerThread, std::ref(ring), std::ref(ing));
    std::thread cap(captureThread, ccl.Get(), cc.Get(), std::cref(cfmt), std::ref(ring), std::ref(cst));
    while (!gCaptureReady.load()) Sleep(1);
    LARGE_INTEGER freq, t0, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    std::thread ren(renderThread, rcl.Get(), rc.Get(), ev, chrome, 20.0, nominalMs, bufferFrames,
                    std::cref(fmt), o.amp, std::ref(rst));
    for (;;) {
        Sleep(50);
        QueryPerformanceCounter(&now);
        if (qpcMs(t0.QuadPart, now.QuadPart, freq.QuadPart) >= o.seconds * 1000.0) break;
        if (FAILED(cst.error) || FAILED(rst.error)) break;
    }
    // Stop the capture first so the analyzed tail never contains the render stop.
    gStopCapture.store(true);
    cap.join();
    ana.join();
    gStopRender.store(true);
    SetEvent(ev);
    ren.join();
    QueryPerformanceCounter(&now);
    double elapsed = qpcMs(t0.QuadPart, now.QuadPart, freq.QuadPart) / 1000.0;

    AnalyzerResult r = an.finish();
    const IngestStats& ist = ing.st;
    bool complete = SUCCEEDED(rst.error) && SUCCEEDED(cst.error);
    const char* verdict = verdictOf(r.valid, complete, r.eventsTotal, rst.starvations, r.trustedFraction);

    std::string j = "{";
    j += "\"tool\":\"wasapi-glitch\",\"version\":3";
    j += ",\"verdict\":\"" + std::string(verdict) + "\"";
    j += ",\"mode\":\"" + o.mode + "\"";
    j += ",\"device\":\"" + jsonEscape(devName) + "\"";
    j += ",\"format\":\"" + fmt.describe() + "\"";
    j += ",\"init_path\":\"" + initPath + "\"";
    j += ",\"period_frames\":" + std::to_string(periodFrames);
    j += ",\"period_ms\":" + fmtD(periodFrames * 1000.0 / fmt.rate);
    j += ",\"buffer_frames\":" + std::to_string(bufferFrames);
    j += ",\"amp\":" + fmtD(o.amp, 4);
    j += ",\"seconds\":" + fmtD(elapsed);
    j += ",\"complete\":" + std::string(complete ? "true" : "false");
    if (FAILED(rst.error)) j += ",\"render_error\":\"" + hrStr(rst.error) + "\"";
    if (FAILED(cst.error)) j += ",\"capture_error\":\"" + hrStr(cst.error) + "\"";
    j += ",\"render_mmcss\":" + std::string(rst.mmcss ? "true" : "false");
    j += ",\"render_events\":" + std::to_string(rst.events);
    j += ",\"starvations\":" + std::to_string(rst.starvations);
    j += ",\"start_starvations\":" + std::to_string(rst.startStarvations);
    j += ",\"preroll_frames\":" + std::to_string(rst.prerollFrames);
    j += ",\"starvation_times_ms\":[";
    for (size_t i = 0; i < rst.starvationTimesMs.size(); ++i) j += (i ? "," : "") + fmtD(rst.starvationTimesMs[i], 1);
    j += "]";
    j += ",\"max_event_interval_ms\":" + fmtD(rst.maxIntervalMs);
    j += ",\"mean_event_interval_ms\":" + fmtD(rst.meanIntervalMs);
    j += ",\"late_events\":" + std::to_string(rst.lateEvents);
    j += ",\"event_timeouts\":" + std::to_string(rst.eventTimeouts);
    j += ",\"getbuffer_failures\":" + std::to_string(rst.getBufferFailures);
    j += ",\"frames_written\":" + std::to_string(rst.framesWritten);
    j += ",\"capture_poll_ms\":" + fmtD(kCapturePollMs, 1);
    j += ",\"capture_mmcss\":" + std::string(cst.mmcss ? "true" : "false");
    j += ",\"capture_mmcss_high\":" + std::string(cst.mmcssHigh ? "true" : "false");
    j += ",\"capture_max_packets_per_wake\":" + std::to_string(cst.maxPacketsPerWake);
    j += ",\"loopback_buffer_frames\":" + std::to_string(loopbackBufferFrames);
    j += ",\"loopback_packets\":" + std::to_string(ist.packets);
    j += ",\"loopback_frames\":" + std::to_string(ist.frames);
    j += ",\"loopback_first_packet_discontinuity\":" + std::string(ist.firstPacketDiscontinuity ? "true" : "false");
    j += ",\"loopback_discontinuity_flags\":" + std::to_string(ist.discontinuityFlags);
    j += ",\"loopback_discontinuity_t_ms\":[";
    for (size_t i = 0; i < ist.discontinuityTimesMs.size(); ++i) j += (i ? "," : "") + fmtD(ist.discontinuityTimesMs[i], 1);
    j += "]";
    j += ",\"loopback_devpos_gaps\":" + std::to_string(ist.devposGaps);
    j += ",\"loopback_devpos_backsteps\":" + std::to_string(ist.devposBacksteps);
    j += ",\"loopback_devpos_jitter\":" + std::to_string(ist.devposJitter);
    j += ",\"loopback_devpos_unavailable\":" + std::string(ist.devposUnavailable ? "true" : "false");
    j += ",\"loopback_qpc_gaps\":" + std::to_string(ist.qpcGaps);
    j += ",\"loopback_lost_frames\":" + std::to_string(ist.lostFrames);
    j += ",\"loopback_silent_flags\":" + std::to_string(ist.silentFlags);
    j += ",\"loopback_silent_flags_after_signal\":" + std::to_string(ist.silentFlagsAfterSignal);
    j += ",\"loopback_getbuffer_failures\":" + std::to_string(cst.getBufferFailures);
    j += ",\"loopback_ring_overflows\":" + std::to_string(cst.ringOverflows);
    j += ",\"analyzer_valid\":" + std::string(r.valid ? "true" : "false");
    if (!r.reason.empty()) j += ",\"analyzer_reason\":\"" + jsonEscape(r.reason) + "\"";
    j += ",\"gain\":" + fmtD(r.gain, 4);
    j += ",\"signal_start_ms\":" + fmtD(r.signalStartFrame >= 0 ? r.signalStartFrame * 1000.0 / cfmt.rate : -1.0);
    j += ",\"analyzed_ms\":" + fmtD(r.analyzedMs, 1);
    j += ",\"trusted_fraction\":" + fmtD(r.trustedFraction, 5);
    j += ",\"untrusted_ms_total\":" + fmtD(r.untrustedMs);
    j += ",\"untrusted_windows_total\":" + std::to_string(r.untrustedWindows.size());
    j += ",\"untrusted_windows\":" + windowsJson(r.untrustedWindows, cfmt.rate, 20);
    j += ",\"events_total\":" + std::to_string(r.eventsTotal);
    j += ",\"events_in_untrusted\":" + std::to_string(r.untrustedEvents.size());
    j += ",\"events_per_second\":[";
    for (size_t i = 0; i < r.perSecond.size(); ++i) j += (i ? "," : "") + std::to_string(r.perSecond[i]);
    j += "]";
    j += ",\"longest_silence_ms\":" + fmtD(r.longestSilenceMs);
    j += ",\"first_events\":" + eventsJson(r.events, cfmt.rate, 20);
    j += ",\"first_untrusted_events\":" + eventsJson(r.untrustedEvents, cfmt.rate, 20);
    j += "}";
    printf("%s\n", j.c_str());
    fflush(stdout);

    CoTaskMemFree(mix);
    CoTaskMemFree(cmix);
    CloseHandle(ev);
    cc.Reset(); ccl.Reset(); rc.Reset(); rcl.Reset(); dev.Reset(); en.Reset();
    CoUninitialize();
    return complete ? 0 : 4;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    Options o;
    if (!parseArgs(argc, argv, o)) { usage(); return 3; }
    if (o.selftest) return runSelftest() ? 0 : 1;
    return run(o);
}
