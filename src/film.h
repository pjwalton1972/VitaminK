// SPDX-License-Identifier: GPL-3.0-or-later
// Films: MP4 files of H.264 pictures and AAC sound. We read the files; the decoding is the device's own on Android,
// and FFmpeg's libavcodec elsewhere, if it's installed (it's only looked for when a film starts).
#pragma once
#include "vfs.h"
#include <functional>
#include <memory>

namespace film {
struct Info { bool video = false, audio = false; u32 width = 0, height = 0, rate = 0, channels = 0; u64 length_ms = 0; };
struct Picture { i64 at_us = 0; Bytes data; u32 width = 0, height = 0; };             // brightness, then the two colours by turns at half the size: width x height x 1.5 bytes
struct Sound { i64 at_us = 0; std::vector<i16> data; };    // all channels, by turns
class Player {
public:
    virtual ~Player() = default;
    virtual const Info& info() const = 0;
    virtual void enable(bool video, bool audio) = 0;       // before start
    virtual void start(i64 from_us, bool looping) = 0;     // also to jump
    // The newest picture that's due, or the next piece of sound. Waits a moment for the decoder if it has to.
    virtual bool picture(i64 now_us, Picture& out) = 0;
    virtual bool sound(i64 now_us, Sound& out) = 0;
    virtual bool over(i64 now_us) = 0;
    virtual std::string trouble() = 0;                     // what went wrong, once
};
std::unique_ptr<Player> open(std::shared_ptr<Vfs::File> f); // throws Error

// One stream's decoder
struct Track { bool video = false; u32 width = 0, height = 0, rate = 0, channels = 0; Bytes sps, pps, config; };
class Decoder {
public:
    virtual ~Decoder() = default;
    virtual bool send(const Bytes& data, i64 at_us) = 0;   // false: it's full, so take something out first. Nothing in `data`: that was the last.
    enum Got { Nothing, Something, End };
    virtual Got take(Picture* p, Sound* s, u32 wait_us = 0) = 0; // (a device's own decoders work by themselves, so there may be nothing just yet)
};
std::unique_ptr<Decoder> make_decoder(const Track& t);     // throws Error
std::unique_ptr<Decoder> make_decoder_apart(const Track& t); // the same, with a thread of its own where decoding takes time, so that nothing here waits

// A film's streams piece by piece, as they're stored, for programs that do the rest themselves.
struct Piece { bool video = false, key = false; i64 at_us = 0; u64 pos = 0; u32 size = 0; };
class Pieces {
public:
    virtual ~Pieces() = default;
    virtual const Info& info() const = 0;
    virtual const Track& track(bool video) const = 0;
    virtual const std::vector<Piece>& all() const = 0;     // in the file's order
    virtual Bytes get(const Piece& p) = 0;                 // pictures come with the marks between their parts that decoders look for
};
bool picture_size(const Bytes& sps, u32& w, u32& h);    // from what comes before the pictures
std::unique_ptr<Pieces> take_apart(std::shared_ptr<Vfs::File> f); // throws Error
}
