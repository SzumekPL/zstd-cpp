#pragma once
// C++17/C++23 RAII wrapper for zstd 1.6.0: one-shot compress/decompress to std::vector and streaming
// Compressor/Decompressor. Errors carry the library's ZSTD_ErrorCode as std::error_code (zstd::errc).

#include <zstd.h>
#include <zstd_errors.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace zstd {

// errc, category(), Error, Bytes, Step and EndDirective are shared by the C++17 and C++23 variants
// below: one category object, so error codes compare equal in a program that mixes both standards.

// The ZSTD_ErrorCode values of zstd_errors.h under their C names, as std::error_code:
// e.code == zstd::errc::corruption_detected. Only the ones zstd calls stable (below 100).
enum class errc {
    GENERIC = ZSTD_error_GENERIC,
    prefix_unknown = ZSTD_error_prefix_unknown,
    version_unsupported = ZSTD_error_version_unsupported,
    frameParameter_unsupported = ZSTD_error_frameParameter_unsupported,
    frameParameter_windowTooLarge = ZSTD_error_frameParameter_windowTooLarge,
    corruption_detected = ZSTD_error_corruption_detected,
    checksum_wrong = ZSTD_error_checksum_wrong,
    literals_headerWrong = ZSTD_error_literals_headerWrong,
    dictionary_corrupted = ZSTD_error_dictionary_corrupted,
    dictionary_wrong = ZSTD_error_dictionary_wrong,
    dictionaryCreation_failed = ZSTD_error_dictionaryCreation_failed,
    parameter_unsupported = ZSTD_error_parameter_unsupported,
    parameter_combination_unsupported = ZSTD_error_parameter_combination_unsupported,
    parameter_outOfBound = ZSTD_error_parameter_outOfBound,
    tableLog_tooLarge = ZSTD_error_tableLog_tooLarge,
    maxSymbolValue_tooLarge = ZSTD_error_maxSymbolValue_tooLarge,
    maxSymbolValue_tooSmall = ZSTD_error_maxSymbolValue_tooSmall,
    cannotProduce_uncompressedBlock = ZSTD_error_cannotProduce_uncompressedBlock,
    stabilityCondition_notRespected = ZSTD_error_stabilityCondition_notRespected,
    stage_wrong = ZSTD_error_stage_wrong,
    init_missing = ZSTD_error_init_missing,
    memory_allocation = ZSTD_error_memory_allocation,
    workSpace_tooSmall = ZSTD_error_workSpace_tooSmall,
    dstSize_tooSmall = ZSTD_error_dstSize_tooSmall,
    srcSize_wrong = ZSTD_error_srcSize_wrong,
    dstBuffer_null = ZSTD_error_dstBuffer_null,
    noForwardProgress_destFull = ZSTD_error_noForwardProgress_destFull,
    noForwardProgress_inputEmpty = ZSTD_error_noForwardProgress_inputEmpty,
};

} // namespace zstd

template <>
struct std::is_error_code_enum<zstd::errc> : std::true_type {};

namespace zstd {

// name() "zstd"; message() is ZSTD_getErrorString()'s text.
inline const std::error_category& category() noexcept
{
    struct Category : std::error_category {
        const char* name() const noexcept override { return "zstd"; }
        std::string message(int c) const override { return ZSTD_getErrorString(static_cast<ZSTD_ErrorCode>(c)); }
    };
    static const Category c;
    return c;
}

inline std::error_code make_error_code(errc e) noexcept { return {static_cast<int>(e), category()}; }

struct Error {
    std::error_code code; // compare: e.code == zstd::errc::corruption_detected
    std::string message;  // code.message(): zstd gives no other text
};

using Bytes = std::vector<std::uint8_t>;

// What one streaming call did.
struct Step {
    std::size_t read;      // bytes taken from the front of `in`
    std::size_t written;   // bytes put at the front of `out`
    std::size_t remaining; // the C result; 0: done (see Compressor::compress, Decompressor::decompress)
};

// What Compressor::compress does after taking its input (ZSTD_e_continue, ZSTD_e_flush, ZSTD_e_end).
enum class EndDirective { Continue = ZSTD_e_continue, Flush = ZSTD_e_flush, End = ZSTD_e_end };

} // namespace zstd

// C++23: std::expected and std::span. Older: the header-only tl::expected and span-lite (which
// itself uses std::span in C++20), fetched by CMake and installed next to this header.
// Each variant opens its own inline namespace, so a program mixing C++17 and C++23 targets gets
// distinct symbols instead of one inline function name with two different return types.
#if __has_include(<version>)
#include <version>
#endif
#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
#include <expected>
#include <span>
namespace zstd { inline namespace cxx23 {
using std::expected;
using std::span;
using std::unexpected;
#else
#include <nonstd/span.hpp>
#include <tl/expected.hpp>
namespace zstd { inline namespace cxx17 {
using nonstd::span;
using tl::expected;
using tl::unexpected;
#endif

template <class T>
using Result = expected<T, Error>;

// The exception API for every function: throws std::system_error(code, message).
template <class T>
T orThrow(Result<T> r)
{
    if (!r) {
        const Error& e = r.error();
        if (e.message == e.code.message())
            throw std::system_error(e.code); // what() would repeat the same text twice
        throw std::system_error(e.code, e.message);
    }
    if constexpr (!std::is_void_v<T>)
        return std::move(*r);
}

// What every function reads: a std::string, std::string_view or literal (without the NUL at its end), a std::vector,
// std::array or span of std::uint8_t. Does not own the bytes: like a std::string_view, it is for parameters.
class Input : public span<const std::uint8_t> {
    using Span = span<const std::uint8_t>;

public:
    Input() = default;

    template <class T, std::enable_if_t<std::is_convertible_v<const T&, Span>, int> = 0>
    Input(const T& data) : Span(data)
    {
    }

    // Classes only. Not a char*: in f(p, n) the size n would be taken for the next parameter. Say
    // std::string_view(p, n).
    template <class T, std::enable_if_t<std::is_class_v<T> && !std::is_convertible_v<const T&, Span> &&
                                            std::is_convertible_v<const T&, std::string_view>, int> = 0>
    Input(const T& text)
        : Span(reinterpret_cast<const std::uint8_t*>(std::string_view(text).data()), std::string_view(text).size())
    {
    }

    // A literal or a constant array: all of it, but for one NUL at its end. A NUL inside is data.
    template <std::size_t N>
    Input(const char (&text)[N]) : Input(std::string_view(text, text[N - 1] == '\0' ? N - 1 : N))
    {
    }

    // A buffer, not text: say how much of it is data, std::string_view(buf, n).
    template <std::size_t N>
    Input(char (&)[N]) = delete;

    // {pointer, size} and {first, last}, as for a span.
    template <class It, std::enable_if_t<std::is_constructible_v<Span, It, std::size_t>, int> = 0>
    Input(It first, std::size_t size) : Span(first, size)
    {
    }
    template <class It, class End,
              std::enable_if_t<!std::is_integral_v<End> && std::is_constructible_v<Span, It, End>, int> = 0>
    Input(It first, End last) : Span(first, last)
    {
    }
};

// Decompressed bytes as text, without a copy: std::string s(asText(bytes)). Valid as long as the bytes.
inline std::string_view asText(span<const std::uint8_t> bytes) noexcept
{
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

namespace detail {

inline unexpected<Error> fail(ZSTD_ErrorCode e)
{
    const std::error_code code(e, category());
    return unexpected<Error>(Error{code, code.message()});
}

struct Free {
    void operator()(ZSTD_CCtx* c) const noexcept { ZSTD_freeCCtx(c); }
    void operator()(ZSTD_DCtx* d) const noexcept { ZSTD_freeDCtx(d); }
};

// One ZSTD_compressStream2/ZSTD_decompressStream call on the spans. Any error frees the context: zstd.h
// leaves it undefined, and calling again on it is undefined behaviour.
template <class Ctx, class Fn>
Result<Step> step(std::unique_ptr<Ctx, Free>& ctx, Input in, span<std::uint8_t> out, Fn call)
{
    if (!ctx) // moved-from object, or a call after an error: C would crash on NULL
        return fail(ZSTD_error_init_missing);
    ZSTD_inBuffer i{in.data(), in.size(), 0};
    ZSTD_outBuffer o{out.data(), out.size(), 0};
    const std::size_t r = call(ctx.get(), &o, &i);
    if (ZSTD_isError(r)) {
        ctx.reset();
        return fail(ZSTD_getErrorCode(r));
    }
    return Step{i.pos, o.pos, r};
}

} // namespace detail

// Streaming compressor. Owns a ZSTD_CCtx; move-only. After an error or a move from it, every call
// gives init_missing: create a new one.
class Compressor {
public:
    // level: ZSTD_minCLevel()..ZSTD_maxCLevel() (negative: faster), 0 is the default, 3; as in C, a
    // level out of range is clamped. checksum: the decoder verifies the content (4 bytes per frame).
    // Errors: memory_allocation.
    static Result<Compressor> create(int level = ZSTD_CLEVEL_DEFAULT, bool checksum = false)
    {
        Compressor c;
        if (!c.ctx_)
            return detail::fail(ZSTD_error_memory_allocation);
        std::size_t r = ZSTD_CCtx_setParameter(c.ctx_.get(), ZSTD_c_compressionLevel, level);
        if (!ZSTD_isError(r))
            r = ZSTD_CCtx_setParameter(c.ctx_.get(), ZSTD_c_checksumFlag, checksum);
        if (ZSTD_isError(r))
            return detail::fail(ZSTD_getErrorCode(r));
        return c;
    }

    // One ZSTD_compressStream2 call; call again with the part of `in` not yet read.
    // Continue: zstd decides when to write; done when all of `in` is read. Flush: repeat until
    // Step::remaining is 0, then everything read so far can be decoded. End: repeat until
    // Step::remaining is 0, then the frame is complete and the next call starts a new one.
    // Errors: memory_allocation.
    Result<Step> compress(Input in, span<std::uint8_t> out, EndDirective end)
    {
        return detail::step(ctx_, in, out, [end](ZSTD_CCtx* c, ZSTD_outBuffer* o, ZSTD_inBuffer* i) {
            return ZSTD_compressStream2(c, o, i, static_cast<ZSTD_EndDirective>(end));
        });
    }

private:
    Compressor() : ctx_(ZSTD_createCCtx()) {}
    std::unique_ptr<ZSTD_CCtx, detail::Free> ctx_;
};

// Streaming decompressor. Owns a ZSTD_DCtx; move-only. After an error or a move from it, every call
// gives init_missing: create a new one.
class Decompressor {
public:
    // Errors: memory_allocation.
    static Result<Decompressor> create()
    {
        Decompressor d;
        if (!d.ctx_)
            return detail::fail(ZSTD_error_memory_allocation);
        return d;
    }

    // One ZSTD_decompressStream call; call again with the part of `in` not yet read and more room.
    // Step::remaining 0: a frame is complete and fully written; the next call starts the next frame.
    // Otherwise: a hint for the size of the next `in`. At the end of the input, look at the last call that
    // read anything: if it did not give 0, the input was cut short. (With nothing to read after a complete
    // frame, a call gives the hint for a next frame.)
    // Skippable frames give no output.
    // Errors: prefix_unknown (not zstd), corruption_detected, checksum_wrong, dictionary_wrong,
    // frameParameter_windowTooLarge (the frame needs a window over 128 MB), memory_allocation,
    // noForwardProgress_* (16 calls in a row inside a frame with no input or no room), ...
    Result<Step> decompress(Input in, span<std::uint8_t> out)
    {
        return detail::step(ctx_, in, out, ZSTD_decompressStream);
    }

private:
    Decompressor() : ctx_(ZSTD_createDCtx()) {}
    std::unique_ptr<ZSTD_DCtx, detail::Free> ctx_;
};

// Compresses all of src into one zstd frame (ZSTD_compress), which declares its content size.
// level: as in Compressor::create. Errors: memory_allocation, srcSize_wrong (src over
// ZSTD_MAX_INPUT_SIZE). Like any std::vector, the output can throw std::bad_alloc.
inline Result<Bytes> compress(Input src, int level = ZSTD_CLEVEL_DEFAULT)
{
    const std::size_t bound = ZSTD_compressBound(src.size());
    if (ZSTD_isError(bound))
        return detail::fail(ZSTD_getErrorCode(bound));
    Bytes out(bound);
    const std::size_t n = ZSTD_compress(out.data(), out.size(), src.data(), src.size(), level);
    if (ZSTD_isError(n))
        return detail::fail(ZSTD_getErrorCode(n));
    out.resize(n);
    out.shrink_to_fit(); // the buffer was sized for the worst case; the output is usually far smaller
    return out;
}

// Decompresses every frame in src, one after another, and skips skippable frames: what ZSTD_decompress
// gives for a buffer of maxSize bytes, without allocating maxSize bytes up front.
// Errors: dstSize_tooSmall (more than maxSize bytes), srcSize_wrong (src cut short, or something else
// follows the last frame), prefix_unknown (not zstd), corruption_detected, checksum_wrong (or cut short),
// dictionary_wrong, memory_allocation, ... As in C, an empty src holds no frames and gives no bytes.
// shortcut: only the first frame's declared size is used. If there is none and src is packed over 4:1, or
// more frames follow, src is decoded again from the start into a buffer 4 x bigger: usually up to 2.3 x the
// work in all, at worst (crafted input) about 10 tries; use Decompressor for big data of that kind.
inline Result<Bytes> decompress(Input src, std::size_t maxSize)
{
    // The size a frame declares can be forged, so it only picks the first buffer, never above limit:
    // maxSize, or what src can really hold (a block takes 4 bytes or more and gives 128 KB or less).
    // 2 MB on top fit the largest size a corrupt block can state, so zstd reports it as corrupt.
    const std::uint64_t most = src.size() / 4 * std::uint64_t{ZSTD_BLOCKSIZE_MAX} + (2 << 20);
    const auto limit = static_cast<std::size_t>(std::min<std::uint64_t>(maxSize, most));
    std::uint64_t guess = ZSTD_getFrameContentSize(src.data(), src.size()); // of the first frame
    if (guess == 0 || guess >= ZSTD_CONTENTSIZE_ERROR) // skippable or empty; an error or not declared
        guess = 4 * std::uint64_t{src.size()};
    for (auto room = static_cast<std::size_t>(std::min<std::uint64_t>(guess, limit));;) {
        Bytes out(room);
        const std::size_t n = ZSTD_decompress(out.data(), out.size(), src.data(), src.size());
        if (!ZSTD_isError(n)) {
            out.resize(n);
            out.shrink_to_fit();
            return out;
        }
        if (ZSTD_getErrorCode(n) != ZSTD_error_dstSize_tooSmall || room == limit)
            return detail::fail(ZSTD_getErrorCode(n));
        // Every try reads src again, so a tiny first frame must not make many small steps.
        const std::size_t base = std::max<std::size_t>(room, src.size());
        room = base > limit / 4 ? limit : base * 4;
    }
}

}} // namespace zstd::cxx23 or zstd::cxx17
