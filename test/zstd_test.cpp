#undef NDEBUG // keep asserts in Release builds
#include <zstd.hpp>

#include <algorithm>
#include <cassert>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>
#ifdef _MSC_VER
#include <crtdbg.h>
#include <cstdlib>
#endif

// The wrapper must behave exactly like the C API, above all on bad input. zstd does not use errno, so
// the ZSTD_ErrorCode (and the counts and bytes written) is all there is to compare: every error must
// carry the C code in zstd::category(), with that code's message.
// Deliberate differences (fixes):
//  1. After any error a Compressor/Decompressor frees its context and returns init_missing. zstd.h: the
//     context is undefined then and calling again is undefined behaviour. The test never makes that C call.
//  2. A moved-from Compressor/Decompressor returns init_missing; C would dereference NULL.
//  3. The end directive is zstd::EndDirective and the checksum flag a bool, so the values C rejects (-1, 3)
//     need a cast; cast ones still behave as in C.
//  4. decompress(src, maxSize) is compared with ZSTD_decompress into a buffer of maxSize bytes, but it
//     allocates less. For a few corrupt blocks C's answer depends on that size: corruption_detected for a
//     small buffer, dstSize_tooSmall for a big one (zstd then keeps the block's literals in the buffer,
//     and the block runs into them). The wrapper, which starts small, says corruption_detected.

static_assert(std::is_nothrow_move_constructible_v<zstd::Compressor> && !std::is_copy_constructible_v<zstd::Compressor>);
static_assert(std::is_nothrow_move_constructible_v<zstd::Decompressor> && !std::is_copy_constructible_v<zstd::Decompressor>);

namespace {

using Bytes = std::vector<std::uint8_t>;
using In = zstd::span<const std::uint8_t>;
using End = zstd::EndDirective;

int compared = 0, errors = 0, fix4 = 0;
constexpr std::uint8_t kFill = 0xEE; // output buffers start with this, one guard byte past the room
constexpr std::size_t kBlock = ZSTD_BLOCKSIZE_MAX;
constexpr std::size_t kMB = 1 << 20;

Bytes bytes(std::string_view s) { return Bytes(s.begin(), s.end()); }

Bytes cat(std::initializer_list<Bytes> parts)
{
    Bytes all;
    for (const Bytes& p : parts)
        all.insert(all.end(), p.begin(), p.end());
    return all;
}

Bytes cut(const Bytes& b, std::size_t n) { return Bytes(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(n)); }

std::uint32_t next(std::uint32_t& seed)
{
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

Bytes pseudoRandom(std::size_t n, std::uint32_t seed)
{
    Bytes v(n);
    for (auto& b : v)
        b = static_cast<std::uint8_t>(next(seed));
    return v;
}

// Words in random order: compresses into real blocks (literals and sequences), unlike noise or runs.
Bytes text(std::size_t n, std::uint32_t seed)
{
    const std::string_view words[] = {"zstd ", "frame ", "block ", "literals ", "sequence ", "\n", "0123456789 ", "x"};
    Bytes v;
    while (v.size() < n) {
        const std::string_view w = words[next(seed) % 8];
        v.insert(v.end(), w.begin(), w.end());
    }
    v.resize(n);
    return v;
}

// --- Hand-made frames (RFC 8878), for what the compressor never writes ------------------------------
Bytes littleEndian(std::uint64_t value, int size)
{
    Bytes v;
    for (int i = 0; i < size; ++i)
        v.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
    return v;
}
const Bytes kMagic = littleEndian(ZSTD_MAGICNUMBER, 4);
// A frame header that declares `size` as the content size (8 bytes, single segment: window = size).
Bytes sized(std::uint64_t size) { return cat({kMagic, {0xE0}, littleEndian(size, 8)}); }
// A frame header with no content size and a window of 2^(10 + windowExponent) bytes.
Bytes unsized(int windowExponent) { return cat({kMagic, {0x00, static_cast<std::uint8_t>(windowExponent << 3)}}); }
enum Type { raw = 0, rle = 1, compressedBlock = 2, reserved = 3 };
Bytes block(Type type, std::size_t size, bool last, const Bytes& body)
{
    return cat({littleEndian((size << 3) | (static_cast<unsigned>(type) << 1) | (last ? 1u : 0u), 3), body});
}
Bytes skippable(std::uint32_t declared, const Bytes& body, std::uint32_t variant = 0)
{
    return cat({littleEndian(ZSTD_MAGIC_SKIPPABLE_START + variant, 4), littleEndian(declared, 4), body});
}

// ----------------------------------------------------------------------------------------------------

// The wrapper's error is exactly the C error code, in the zstd category, with its message.
bool is(const zstd::Error& e, int raw)
{
    return e.code == std::error_code(raw, zstd::category()) && e.message == ZSTD_getErrorString(static_cast<ZSTD_ErrorCode>(raw));
}
bool same(const zstd::Error& e, std::size_t cResult) { return is(e, ZSTD_getErrorCode(cResult)); }

Bytes compressed(const Bytes& src, int level = 3)
{
    Bytes out(ZSTD_compressBound(src.size()));
    const std::size_t n = ZSTD_compress(out.data(), out.size(), src.data(), src.size(), level);
    assert(!ZSTD_isError(n));
    out.resize(n);
    return out;
}

void sameCompress(const Bytes& src, int level)
{
    ++compared;
    const auto ours = zstd::compress(src, level);
    assert(ours && *ours == compressed(src, level));
}

// decompress(src, maxSize) against ZSTD_decompress into a buffer of maxSize bytes (NULL for none: zstd
// tells it apart, and so is the data() of an empty vector). Returns the C result.
std::size_t sameDecompress(const Bytes& src, std::size_t maxSize)
{
    static Bytes buf(16 * kMB + 1); // allocated once: most cases need megabytes of room and use few
    assert(maxSize < buf.size());
    ++compared;
    buf[maxSize] = kFill;
    const std::size_t n = ZSTD_decompress(maxSize ? buf.data() : nullptr, maxSize, src.data(), src.size());
    assert(buf[maxSize] == kFill);
    const auto ours = zstd::decompress(src, maxSize);
    if (ZSTD_isError(n)) {
        ++errors;
        assert(!ours);
        if (!same(ours.error(), n)) { // fix 4: C gives our answer for a smaller buffer
            ++fix4;
            assert(ZSTD_getErrorCode(n) == ZSTD_error_dstSize_tooSmall && is(ours.error(), ZSTD_error_corruption_detected));
            std::size_t room = 1;
            while (room < maxSize && !same(ours.error(), ZSTD_decompress(buf.data(), room, src.data(), src.size())))
                ++room;
            assert(room < maxSize);
        }
    } else {
        assert(ours && ours->size() == n && std::equal(ours->begin(), ours->end(), buf.begin()));
    }
    return n;
}

// What one streaming call did on the C side.
struct Did {
    std::size_t result, read, written;
    bool failed() const { return ZSTD_isError(result) != 0; }
};

// The same streaming call on a raw context and through the wrapper: same result, counts and bytes.
// Appends the bytes written to out.
template <class RawCall, class OursCall>
Did sameStep(RawCall rawCall, OursCall oursCall, In in, std::size_t room, Bytes& out)
{
    ++compared;
    Bytes a(room + 1, kFill), b(room + 1, kFill);
    ZSTD_inBuffer i{in.data(), in.size(), 0};
    ZSTD_outBuffer o{a.data(), room, 0};
    const std::size_t r = rawCall(&o, &i);
    const zstd::Result<zstd::Step> s = oursCall(in, zstd::span<std::uint8_t>(b.data(), room));
    assert(a == b && a.back() == kFill);
    if (ZSTD_isError(r)) {
        ++errors;
        assert(!s && same(s.error(), r));
        return {r, 0, 0};
    }
    assert(s && s->remaining == r && s->read == i.pos && s->written == o.pos);
    out.insert(out.end(), a.begin(), a.begin() + static_cast<std::ptrdiff_t>(o.pos));
    return {r, i.pos, o.pos};
}

// A raw compression context and a Compressor with the same parameters, called side by side.
class Compressors {
public:
    explicit Compressors(int level, int checksum = 0)
        : raw_(ZSTD_createCCtx()), ours_(zstd::Compressor::create(level, checksum != 0))
    {
        assert(raw_ && ours_);
        assert(!ZSTD_isError(ZSTD_CCtx_setParameter(raw_, ZSTD_c_compressionLevel, level)));
        assert(!ZSTD_isError(ZSTD_CCtx_setParameter(raw_, ZSTD_c_checksumFlag, checksum)));
    }
    ~Compressors() { ZSTD_freeCCtx(raw_); }
    Compressors(const Compressors&) = delete;
    Compressors& operator=(const Compressors&) = delete;

    Did call(In in, std::size_t room, End end, Bytes& out)
    {
        return sameStep([&](auto* o, auto* i) { return ZSTD_compressStream2(raw_, o, i, static_cast<ZSTD_EndDirective>(end)); },
                        [&](auto i, auto o) { return ours_->compress(i, o, end); }, in, room, out);
    }
    zstd::Compressor& ours() { return *ours_; }

private:
    ZSTD_CCtx* raw_;
    zstd::Result<zstd::Compressor> ours_;
};

// Streaming compression side by side: `src` in pieces of inStep bytes, `room` bytes of output per call,
// Continue until all input is read (with one Flush halfway), then End until the frame is complete.
Bytes sameStreamCompress(const Bytes& src, int level, int checksum, std::size_t inStep, std::size_t room)
{
    Compressors c(level, checksum);
    Bytes out;
    bool flushed = false;
    for (In rest(src); !rest.empty();) {
        const Did d = c.call(rest.first(std::min(inStep, rest.size())), room, End::Continue, out);
        assert(!d.failed());
        rest = rest.subspan(d.read);
        if (!flushed && rest.size() <= src.size() / 2) {
            while (c.call({}, room, End::Flush, out).result != 0) {
            }
            flushed = true;
            // Everything read so far can be decoded now, although the frame is not complete.
            auto dec = zstd::Decompressor::create();
            Bytes back(src.size());
            const auto s = dec->decompress(out, back);
            assert(s && s->written == src.size() - rest.size() && std::equal(back.begin(), back.begin() + static_cast<std::ptrdiff_t>(s->written), src.begin()));
        }
    }
    while (c.call({}, room, End::End, out).result != 0) {
    }
    return out;
}

// Streaming decompression side by side, like sameStreamCompress, over every frame in src. Stops when
// all is read and written, at an error, or when a call can do nothing more. Returns the last C result.
std::size_t sameStreamDecompress(const Bytes& src, std::size_t inStep, std::size_t room, Bytes& out)
{
    ZSTD_DCtx* raw = ZSTD_createDCtx();
    auto ours = zstd::Decompressor::create();
    assert(raw && ours);
    In rest(src);
    Did d{};
    do {
        d = sameStep([&](auto* o, auto* i) { return ZSTD_decompressStream(raw, o, i); },
                     [&](auto i, auto o) { return ours->decompress(i, o); }, rest.first(std::min(inStep, rest.size())), room, out);
        assert(d.failed() || d.result != 0 || d.read > 0); // 0 comes only from a call that read something
        rest = rest.subspan(d.read);
    } while (!d.failed() && (d.read || d.written) && !(rest.empty() && d.result == 0));
    if (d.failed()) { // fix 1
        Bytes none(room);
        assert(is(ours->decompress(rest, none).error(), ZSTD_error_init_missing));
        assert(is(ours->decompress({}, {}).error(), ZSTD_error_init_missing));
    }
    ZSTD_freeDCtx(raw);
    return d.result;
}

// Text goes in and comes out without a cast; every kind of input gives the same frame as C.
void testText()
{
    using zstd::Input;
    const std::string text = "plain text, plain text";
    const Bytes data = bytes(text), packed = compressed(data);
    const char literal[] = "plain text, plain text"; // its NUL is not data
    // The pairs are what a span takes in braces: compress({pointer, size}).
    for (const Input in : {Input(text), Input(std::string_view(text)), Input(literal), Input(data), Input(In(data)),
                           Input{data.data(), data.size()}, Input{data.data(), 22}, Input{data.begin(), data.end()}}) {
        assert(in.size() == text.size());
        assert(zstd::compress(in) == packed);
    }
    assert(zstd::compress("plain text, plain text") == packed && zstd::compress({data.data(), data.size()}) == packed);
    assert(zstd::compress({}) == compressed({}));
    const std::string packedText(zstd::asText(packed));
    const Bytes back = zstd::orThrow(zstd::decompress(packedText, 100));
    assert(std::string(zstd::asText(back)) == text && zstd::asText(Bytes()).empty());

    Bytes buf(100);
    auto c = zstd::orThrow(zstd::Compressor::create());
    const zstd::Step packedStep = zstd::orThrow(c.compress(text, buf, End::End));
    assert(packedStep.read == text.size() && packedStep.remaining == 0);
    auto d = zstd::orThrow(zstd::Decompressor::create());
    const zstd::Step s = zstd::orThrow(d.decompress(packedText, buf));
    assert(s.remaining == 0 && zstd::asText(In(buf).first(s.written)) == text);
    assert(zstd::orThrow(d.decompress({}, buf)).remaining != 0); // nothing read: the hint for a next frame

    const std::string zeros("a\0b", 3); // a NUL inside is data
    assert(Input(zeros).size() == 3 && Input(std::string()).empty() && Input().empty());
    const struct {
        char text[3], after[2];
    } noNul = {{'a', 'b', 'c'}, {'d', '\0'}};
    assert(Input(noNul.text).size() == 3); // not read past its end
    static const char blob[] = {1, 0, 2, 3};
    assert(Input("ab\0cd").size() == 5 && Input(blob).size() == 4 && Input("").empty()); // only the last NUL goes
    // Not a pointer: in compress(p, n) the size n would be the level.
    static_assert(!std::is_constructible_v<Input, const char*> && !std::is_constructible_v<Input, char*> &&
                  !std::is_constructible_v<Input, std::nullptr_t>);
    static_assert(!std::is_constructible_v<Input, char (&)[8]> && std::is_constructible_v<Input, const char (&)[8]>);
    static_assert(!std::is_constructible_v<Input, std::vector<int>> && !std::is_constructible_v<Input, int>);
}

} // namespace

int main()
{
#ifdef _MSC_VER // a failed assert prints and exits instead of opening a dialog
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif

    const Bytes inputs[] = {
        {},                          // empty: data() may be NULL
        {0x00},                      // one byte
        bytes("hello"),              //
        Bytes(kBlock, 'x'),          // one full block, as a run
        Bytes(kBlock + 1, 'x'),      // one byte over: two blocks
        pseudoRandom(kBlock, 1),     // one full block that does not compress
        pseudoRandom(kBlock + 1, 2), // one byte over
        text(1000, 3),               //
        text(300000, 4),             // several compressed blocks
    };

    // --- One-shot compress: every input x every level, also out of range (clamped by zstd) ----------
    for (const Bytes& src : inputs)
        for (int level : {INT_MIN, ZSTD_minCLevel() - 1, ZSTD_minCLevel(), -1, 0, 1, 3, 12, 19, 22, 23, INT_MAX})
            sameCompress(src, level);
    assert(zstd::compress(inputs[7]) == compressed(inputs[7], ZSTD_defaultCLevel()));

    // --- One-shot decompress: valid, cut, corrupt, foreign and multi-frame input ----------------------
    std::vector<Bytes> streams;
    for (const Bytes& src : inputs) {
        streams.push_back(compressed(src));
        streams.push_back(compressed(src, 19));
        streams.push_back(sameStreamCompress(src, 3, 1, SIZE_MAX, 1000)); // no content size, with a checksum
    }
    const Bytes hello = bytes("hello hello hello, zstd!");
    const Bytes z = compressed(hello), empty = compressed({}), big = compressed(inputs[8]);
    const Bytes words = compressed(inputs[7]), checked = sameStreamCompress(inputs[7], 3, 1, SIZE_MAX, 1000);
    assert(ZSTD_getFrameContentSize(checked.data(), checked.size()) == ZSTD_CONTENTSIZE_UNKNOWN);

    for (const Bytes& good : {z, words, checked}) {
        for (std::size_t n = 0; n < good.size(); ++n) // every cut, including nothing at all
            streams.push_back(cut(good, n));
        for (std::size_t i = 0; i < good.size(); ++i) // every byte corrupted, two ways
            for (int mask : {0x01, 0xFF}) {
                Bytes c = good;
                c[i] = static_cast<std::uint8_t>(c[i] ^ mask);
                streams.push_back(std::move(c));
            }
    }
    streams.push_back(cut(big, big.size() / 2));
    streams.push_back(cut(big, big.size() - 1));
    std::uint32_t seed = 5;
    for (int i = 0; i < 3000; ++i) { // a few random bytes replaced
        Bytes c = i % 3 == 0 ? big : i % 3 == 1 ? words : checked;
        for (std::uint32_t k = next(seed) % 4 + 1; k > 0; --k)
            c[next(seed) % c.size()] = static_cast<std::uint8_t>(next(seed));
        streams.push_back(std::move(c));
    }
    const Bytes x{'x'};
    // The declared content size lies: too much, too little, absurd; 1 is the truth.
    for (std::uint64_t size : std::initializer_list<std::uint64_t>{0, 1, 2, 8 * kMB, 1ull << 40, 1ull << 62, ZSTD_CONTENTSIZE_ERROR - 1,
                                                                   ZSTD_CONTENTSIZE_ERROR, ZSTD_CONTENTSIZE_UNKNOWN})
        streams.push_back(cat({sized(size), block(raw, 1, true, x)}));
    streams.push_back(cat({sized(10), block(rle, kBlock, true, x)}));
    streams.push_back(cat({unsized(7), block(rle, 5, true, x)}));
    streams.push_back(cat({unsized(7), block(rle, kBlock, true, x)}));
    streams.push_back(cat({unsized(7), block(rle, kBlock + 1, true, x)}));        // over the block limit
    streams.push_back(cat({unsized(7), block(rle, 2 * kMB - 1, true, x)}));       // the largest size a block can state
    streams.push_back(cat({unsized(7), block(raw, 2 * kMB - 1, true, x)}));
    streams.push_back(cat({unsized(7), block(reserved, 1, true, x)}));            // reserved block type
    streams.push_back(cat({unsized(7), block(compressedBlock, 1, true, x)}));     // too short to be one
    streams.push_back(cat({unsized(7), block(rle, 5, false, x)}));                // no last block
    streams.push_back(cat({unsized(17), block(rle, 5, true, x)}));                // 128 MB window: the streaming limit
    streams.push_back(cat({unsized(18), block(rle, 5, true, x)}));                // 256 MB
    streams.push_back(cat({unsized(31), block(rle, 5, true, x)}));                // 2^41 bytes
    streams.push_back(cat({kMagic, {0x21, 0x07, 0x01}, block(raw, 1, true, x)})); // needs dictionary 7
    streams.push_back(cat({kMagic, {0x28, 0x01}, block(raw, 1, true, x)}));       // reserved header bit
    streams.push_back(cat({kMagic, {0x24, 0x01}, block(raw, 1, true, x)}));       // checksum missing
    streams.push_back(cat({kMagic, {0x24, 0x01}, block(raw, 1, true, x), {1, 2, 3, 4}})); // checksum wrong
    // "aab" six times with byte 15 corrupted: C's error depends on its buffer size (fix 4).
    streams.push_back({0x28, 0xB5, 0x2F, 0xFD, 0x20, 0x12, 0x4D, 0x00, 0x00, 0x18, 0x61, 0x61, 0x62, 0x01, 0x00, 0x4A, 0x6E, 0x08});
    streams.push_back(bytes("PK\x03\x04 not zstd"));
    streams.push_back(cat({littleEndian(0xFD2FB527, 4), Bytes(20, 0)})); // zstd v0.7, legacy
    // Several frames, skippable frames, and what may follow the last one.
    Bytes bomb = unsized(7);
    for (int i = 0; i < 100; ++i) {
        const Bytes b = block(rle, kBlock, i == 99, x);
        bomb.insert(bomb.end(), b.begin(), b.end());
    }
    streams.push_back(bomb); // 406 bytes that give 12.5 MB
    streams.push_back(cat({z, z}));
    streams.push_back(cat({empty, z, checked, big, empty, words}));
    streams.push_back(cat({skippable(3, {1, 2, 3}), z, skippable(0, {}, 15), z, skippable(1, x, 7)}));
    streams.push_back(skippable(3, {1, 2, 3}));             // nothing else: no output
    streams.push_back(skippable(4, {1, 2, 3}));             // cut
    streams.push_back(skippable(UINT32_MAX, {1, 2, 3}));    // the largest size it can declare
    streams.push_back(cut(skippable(0, {}), 7));            // cut in its header
    streams.push_back(cat({z, skippable(4, {1, 2, 3})}));
    streams.push_back(cat({z, bytes("trailing garbage")})); // srcSize_wrong, not ignored
    streams.push_back(cat({z, Bytes(16, 0)}));              // zero padding
    streams.push_back(cat({z, x}));                         // shorter than a magic number
    streams.push_back(cat({z, cut(z, z.size() / 2)}));      // a cut second frame
    streams.push_back(cat({z, cat({sized(9), block(raw, 1, true, x)})})); // a corrupt second frame
    streams.push_back(cat({bytes("junk"), z}));

    std::vector<std::size_t> sizes; // output size of each stream, 64 if it fails
    for (const Bytes& src : streams) {
        const std::size_t n = sameDecompress(src, 16 * kMB);
        sizes.push_back(ZSTD_isError(n) ? 64 : n);
    }
    for (std::size_t i = 0; i < streams.size(); ++i)
        for (std::size_t maxSize : {std::size_t{0}, sizes[i] - (sizes[i] > 0), sizes[i], sizes[i] + 1, kMB, 4 * kMB})
            sameDecompress(streams[i], maxSize);
    std::printf("one-shot same as C API: %d cases (%d errors, %d times fix 4)\n", compared, errors, fix4);
    assert(fix4 > 0 && fix4 < 10); // rare: with more, the comparison above would prove little

    // --- Streaming: every input in pieces, small and large output room ------------------------------
    for (const Bytes& src : inputs)
        for (std::size_t inStep : {std::size_t{1}, std::size_t{4093}, SIZE_MAX})
            for (std::size_t room : {std::size_t{1}, std::size_t{4093}, src.size() + 1000}) {
                if (src.size() > 1000 && (inStep == 1 || room == 1))
                    continue; // a call per byte: slow and adds nothing over the small inputs
                for (int level : {INT_MIN, -5, 0, 1, 19})
                    for (int checksum : {0, 1}) {
                        const Bytes out = sameStreamCompress(src, level, checksum, inStep, room);
                        Bytes back;
                        assert(sameStreamDecompress(out, inStep, room, back) == 0 && back == src);
                        assert(zstd::decompress(out, src.size()) == src);
                    }
            }
    for (std::size_t i = 0; i < streams.size(); ++i) {
        Bytes out;
        sameStreamDecompress(streams[i], SIZE_MAX, sizes[i] + 1, out);
        for (std::size_t inStep : {std::size_t{1}, std::size_t{7}})
            if (streams[i].size() < 100)
                sameStreamDecompress(streams[i], inStep, 3, out);
    }

    // End with all input in the first call: the frame declares its size, as compress() writes it.
    {
        Compressors c(3);
        Bytes out;
        assert(c.call(hello, 1000, End::End, out).result == 0 && out == z);
        assert(c.call(hello, 1000, End::End, out).result == 0 && out == cat({z, z})); // the next frame
        assert(zstd::decompress(out, 1000) == cat({hello, hello}));
    }
    // Misuse, side by side: no room, other directives and new input while a frame is being ended.
    {
        Compressors c(3, 1);
        Bytes out;
        const Bytes abc = bytes("abcdef");
        assert(c.call({}, 0, End::Continue, out).result == 0);
        assert(c.call(abc, 0, End::Continue, out).read == abc.size());
        assert(c.call(abc, 1, End::Flush, out).result > 0);
        c.call(abc, 2, End::Continue, out);
        c.call({}, 100, End::Flush, out);
        assert(c.call({}, 1, End::End, out).result > 0);
        c.call(abc, 1, End::Continue, out);
        c.call(abc, 1, End::Flush, out);
        while (c.call({}, 1, End::End, out).result != 0) {
        }
        assert(!ZSTD_isError(sameDecompress(out, 100)));
    }
    // Fix 3: bad directives only through a cast. Fix 1: the Compressor is unusable after the error.
    for (int bad : {INT_MIN, -1, 3, INT_MAX}) {
        Compressors c(3);
        Bytes out;
        assert(ZSTD_getErrorCode(c.call(hello, 100, static_cast<End>(bad), out).result) == ZSTD_error_parameter_outOfBound);
        Bytes buf(100);
        assert(is(c.ours().compress(hello, buf, End::End).error(), ZSTD_error_init_missing));
    }
    // No progress inside a frame: C allows 15 calls in a row with nothing to do, then fails.
    for (const std::size_t room : {std::size_t{0}, std::size_t{100}}) {
        ZSTD_DCtx* rawCtx = ZSTD_createDCtx();
        auto ours = zstd::Decompressor::create();
        Bytes out;
        auto call = [&](In in) {
            return sameStep([&](auto* o, auto* i) { return ZSTD_decompressStream(rawCtx, o, i); },
                            [&](auto i, auto o) { return ours->decompress(i, o); }, in, room, out);
        };
        assert(call(In(z).first(z.size() - 1)).read == z.size() - 1);
        for (int i = 1; i < 16; ++i)
            assert(!call({}).failed());
        assert(ZSTD_getErrorCode(call({}).result) == (room ? ZSTD_error_noForwardProgress_inputEmpty : ZSTD_error_noForwardProgress_destFull));
        ZSTD_freeDCtx(rawCtx);
    }
    std::printf("all same as C API: %d cases (%d errors)\n", compared, errors);

    // --- Fix 2: moved-from objects --------------------------------------------------------------------
    {
        auto c = zstd::Compressor::create();
        auto d = zstd::Decompressor::create();
        assert(c && d);
        zstd::Compressor c2 = std::move(*c);
        zstd::Decompressor d2 = std::move(*d);
        Bytes buf(100);
        assert(is(c->compress(hello, buf, End::End).error(), ZSTD_error_init_missing));
        assert(is(d->decompress(z, buf).error(), ZSTD_error_init_missing));
        assert(c2.compress(hello, buf, End::End) && d2.decompress(z, buf));
        *c = std::move(c2); // assigning a live one makes it usable again
        assert(c->compress(hello, buf, End::End));
    }

    // --- Memory: the declared size is never trusted -----------------------------------------------------
    // Any buffer of these sizes would throw: std::bad_alloc, or std::length_error above max_size().
    for (std::uint64_t size : {std::uint64_t{1} << 40, std::uint64_t{1} << 62})
        assert(is(zstd::decompress(cat({sized(size), block(raw, 1, true, x)}), SIZE_MAX).error(), ZSTD_error_corruption_detected));
    assert(zstd::decompress(bomb, SIZE_MAX) == Bytes(100 * kBlock, 'x'));
    assert(is(zstd::decompress(bomb, 100 * kBlock - 1).error(), ZSTD_error_dstSize_tooSmall));
    // The result does not keep the buffers that were bigger than it.
    assert(zstd::decompress(checked, SIZE_MAX)->capacity() < 2 * inputs[7].size());
    assert(zstd::compress(inputs[3])->capacity() < inputs[3].size());
    // compress() of more than zstd takes. The span is never read: ZSTD_compressBound refuses its size.
    assert(is(zstd::compress(In(x.data(), static_cast<std::size_t>(ZSTD_MAX_INPUT_SIZE))).error(),
              ZSTD_getErrorCode(ZSTD_compressBound(static_cast<std::size_t>(ZSTD_MAX_INPUT_SIZE)))));

    // --- Defaults: Compressor::create() is a C context with no parameter set ----------------------------
    {
        ZSTD_CCtx* plain = ZSTD_createCCtx();
        auto c = zstd::Compressor::create();
        assert(plain && c);
        Bytes out;
        const Did d = sameStep([&](auto* o, auto* i) { return ZSTD_compressStream2(plain, o, i, ZSTD_e_end); },
                               [&](auto i, auto o) { return c->compress(i, o, End::End); }, inputs[8], ZSTD_compressBound(inputs[8].size()), out);
        assert(d.result == 0);
        ZSTD_freeCCtx(plain);
    }

    // --- Errors: zstd::errc, the "zstd" category, orThrow ---------------------------------------------
#define SAME(name) static_assert(static_cast<int>(zstd::errc::name) == static_cast<int>(ZSTD_error_##name))
    SAME(GENERIC); SAME(prefix_unknown); SAME(version_unsupported); SAME(frameParameter_unsupported);
    SAME(frameParameter_windowTooLarge); SAME(corruption_detected); SAME(checksum_wrong); SAME(literals_headerWrong);
    SAME(dictionary_corrupted); SAME(dictionary_wrong); SAME(dictionaryCreation_failed); SAME(parameter_unsupported);
    SAME(parameter_combination_unsupported); SAME(parameter_outOfBound); SAME(tableLog_tooLarge);
    SAME(maxSymbolValue_tooLarge); SAME(maxSymbolValue_tooSmall); SAME(cannotProduce_uncompressedBlock);
    SAME(stabilityCondition_notRespected); SAME(stage_wrong); SAME(init_missing); SAME(memory_allocation);
    SAME(workSpace_tooSmall); SAME(dstSize_tooSmall); SAME(srcSize_wrong); SAME(dstBuffer_null);
    SAME(noForwardProgress_destFull); SAME(noForwardProgress_inputEmpty);
#undef SAME
    for (zstd::errc e : {zstd::errc::GENERIC, zstd::errc::prefix_unknown, zstd::errc::init_missing, zstd::errc::noForwardProgress_inputEmpty})
        assert(make_error_code(e).message() == ZSTD_getErrorString(static_cast<ZSTD_ErrorCode>(e)));
    const zstd::Error e = zstd::decompress(bytes("not zstd data"), 100).error();
    assert(e.code == zstd::errc::prefix_unknown && e.code.value() == ZSTD_error_prefix_unknown);
    assert(e.code.category().name() == std::string_view("zstd") && e.message == "Unknown frame descriptor");
    assert(zstd::orThrow(zstd::compress(hello)) == z);
    bool thrown = false;
    try {
        zstd::orThrow(zstd::decompress(bytes("not zstd data"), 100));
    } catch (const std::system_error& ex) {
        thrown = ex.code() == zstd::errc::prefix_unknown;
    }
    assert(thrown);
    std::printf("error: %s\n", e.message.c_str());

    testText();
    std::puts("all tests passed");
}
