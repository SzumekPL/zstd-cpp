<p align="center">
  <img width="439" src="docs/logo.svg" alt="zstd-cpp: zstandard for modern C++">
</p>

<p align="center">
  <img src="https://img.shields.io/badge/C%2B%2B-17%20%7C%2023-a78bfa?style=flat-square" alt="C++17 and C++23">
  <img src="https://img.shields.io/badge/zstd-1.6.0-60a5fa?style=flat-square" alt="zstd 1.6.0">
  <img src="https://img.shields.io/badge/wrapper-one%20header-0ea5e9?style=flat-square" alt="the wrapper is one header">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-3fb950?style=flat-square" alt="MIT license"></a>
</p>

<p align="center">
  <a href="#-quick-start">Quick start</a> ·
  <a href="#-api">API</a> ·
  <a href="#-errors">Errors</a> ·
  <a href="#-differences-from-the-c-api">Differences from C</a>
</p>

<h1></h1>

<img align="right" width="50%" src="docs/typed.svg" alt="The same job: 16 lines in C, 3 with zstd-cpp">

**The zstd you know, without the pain of C.**

A small C++17/C++23 wrapper for [zstd](https://facebook.github.io/zstd/) 1.6.0 (Zstandard), the C library for fast lossless compression.

- **Easy:** one line to pack, one line to unpack.
- **Safe:** contexts free themselves, and a size limit protects you from zip bombs.
- **Clear:** errors are values (`std::expected`), or exceptions with `zstd::orThrow`.
- **Small:** one header, C++17 or C++23.
- **Tested:** 786283 cases compared with the C library.

<br clear="right">

## 🚀 Quick start

### Step 1. Add it to your project

<details>
<summary><b>As a subfolder</b></summary>
<br>

```cmake
add_subdirectory(zstd-cpp)
target_link_libraries(my_app PRIVATE zstd_cpp::zstd_cpp)
```

</details>

<details>
<summary><b>As an installed package</b></summary>
<br>

First `cmake --install build --prefix <folder>`, then:

```cmake
find_package(zstd_cpp CONFIG REQUIRED) # with -DCMAKE_PREFIX_PATH=<folder>
target_link_libraries(my_app PRIVATE zstd_cpp::zstd_cpp)
```

The install puts `zstd.h`, `zstd_errors.h` and the two C++17 headers in the subfolder `zstd_cpp`, and the C library has its own name (`zstd_cpp_c`), so nothing overwrites the files of a system zstd.

</details>

### Step 2. Use it

```cpp
#include <zstd.hpp>
#include <cstdio>
#include <string>

int main()
{
    const std::string data(10000, 'x');

    auto packed = zstd::compress(data);
    if (!packed) {
        std::fprintf(stderr, "compress: %s\n", packed.error().message.c_str());
        return 1;
    }
    auto back = zstd::decompress(*packed, 1 << 20); // at most 1 MiB of output: protects from a zip bomb
    if (!back) {
        std::fprintf(stderr, "decompress: %s\n", back.error().message.c_str());
        return 1;
    }
    std::printf("%zu -> %zu -> %zu bytes\n", data.size(), packed->size(), back->size());
}
```

In parts, when the data is not all in memory, here with exceptions (`zstd::orThrow` throws `std::system_error`):

```cpp
auto c = zstd::orThrow(zstd::Compressor::create(3, true)); // level 3, with a checksum
std::vector<std::uint8_t> out, buf(64 * 1024);
for (zstd::Input rest = data;;) {
    const auto end = rest.empty() ? zstd::EndDirective::End : zstd::EndDirective::Continue;
    const zstd::Step s = zstd::orThrow(c.compress(rest, buf, end));
    out.insert(out.end(), buf.begin(), buf.begin() + s.written);
    rest = rest.subspan(s.read);
    if (end == zstd::EndDirective::End && s.remaining == 0) // the frame is ready
        break;
}

auto d = zstd::orThrow(zstd::Decompressor::create());
std::vector<std::uint8_t> back;
for (zstd::Input rest = out;;) {
    const zstd::Step s = zstd::orThrow(d.decompress(rest, buf));
    back.insert(back.end(), buf.begin(), buf.begin() + s.written);
    rest = rest.subspan(s.read);
    if (s.remaining == 0 && rest.empty()) // the end of the last frame
        break;
    if (s.read == 0 && s.written == 0) // the data was cut
        throw std::system_error(zstd::errc::srcSize_wrong);
}
```

## 📖 API

| Call | What it does |
|---|---|
| `zstd::compress(src, level = 3)` | Compresses all of `src` into one zstd frame (`ZSTD_compress`) with the size of the data in the header, and returns `zstd::Bytes`. |
| `zstd::decompress(src, maxSize)` | Unpacks all frames from `src`, one after another (`ZSTD_decompress`), and returns `zstd::Bytes`. A result longer than `maxSize` is the error `dstSize_tooSmall`. |
| `zstd::Compressor::create(level = 3, checksum = false)` | Creates a compressor for data in parts (`ZSTD_createCCtx`). `checksum` adds 4 bytes of a checksum to each frame, which is checked when unpacking. |
| `Compressor::compress(in, out, end)` | One call of `ZSTD_compressStream2`; `end` is `zstd::EndDirective::Continue`, `Flush` or `End` (in C `ZSTD_e_continue`, `ZSTD_e_flush`, `ZSTD_e_end`). |
| `zstd::Decompressor::create()` | Creates a decompressor for data in parts (`ZSTD_createDCtx`). |
| `Decompressor::decompress(in, out)` | One call of `ZSTD_decompressStream`. |
| `zstd::Step` | The result of one call with a part of the data: `read` (how many bytes were taken from the start of `in`), `written` (how many were written at the start of `out`), `remaining` (the result of the C function; 0 means "ready"). |
| `zstd::Bytes` | `std::vector<std::uint8_t>` |
| `zstd::Result<T>` | `zstd::expected<T, zstd::Error>` |
| `zstd::expected`, `zstd::span` | `std::expected` and `std::span` when the standard library has them (C++23, C++20); in C++17 `tl::expected` and `nonstd::span` (span-lite) with almost the same interface. |
| `zstd::orThrow(result)` | Returns the value or throws `std::system_error` with the same code. |

<details>
<summary><b>Good to know: levels, memory, time, streams</b></summary>
<br>

- `src`, `in` (`zstd::Input`) can be any `std::string`, `std::string_view`, string literal, or a `std::vector`, `std::array` or `span` of bytes, without a cast; `zstd::asText(bytes)` shows the result as text (`std::string_view`). Only the zero at the end of a string literal is dropped. A `char*` pointer and a `char buf[N]` buffer do not compile: use `std::string_view(p, n)`. `out` is a `zstd::span<std::uint8_t>`.
- `level` from 1 (fast) to 22 (strong), negative levels (to -131072) are even faster, 0 means the default 3. zstd changes a level out of range to the nearest one, without an error.
- `decompress` skips "skippable" frames and reads frames without a size in the header. Foreign bytes after the last frame are the error `srcSize_wrong`, the same as cut data. An empty `src` is zero frames, so it gives an empty result, as in C.
- **Memory in `decompress`:** the size in the header can be false, so it is only used to choose the first buffer. The buffer is never bigger than `maxSize` or than what `src` can really hold (128 KiB for each 4 bytes and 2 MiB of reserve). When the result is returned, its copy without the extra space exists for a moment, so the peak is up to 2 × `maxSize`.
- **Time in `decompress`:** the size of the first buffer comes from the header of the first frame, and when it is not there, it is 4 × `src`. If this is not enough (data compressed more than 4 times without a size in the header, or many frames), unpacking starts again with a buffer 4 times bigger: usually up to about 2.3 times more work in total, and for harmful data at most about 10 tries. Read big data of this kind with `Decompressor`.
- `Compressor` and `Decompressor` free the context themselves. You can move them, but you cannot copy them.
- Repeat a call with the rest of `in` (`in.subspan(step.read)`):
  - `Continue`: until all of `in` is read. zstd decides itself when to write something.
  - `Flush`: until `remaining == 0`. Then everything that went in so far can be read.
  - `End`: until `remaining == 0`. Then the frame is ready, and the next call starts a new one.
  - Unpacking: `remaining == 0` is the end of a frame; the next call starts another one. Any other value is a hint how many bytes to give. When the input ends, the last call that read something counts: if it did not give 0, the data is cut. A call with an empty `in` after a ready frame already gives a hint for the next one.
- **After any error** `Compressor` and `Decompressor` free the context, and later calls return `init_missing`. An object after a move works the same way. Create a new one.

</details>

## 🚨 Errors

`result.error()` is `zstd::Error { std::error_code code; std::string message; }`. `code` has the value of `ZSTD_ErrorCode` from C and the category `zstd::category()` with the name `"zstd"`. Compare it with `zstd::errc`, which has the names from C without `ZSTD_error_`: `e.code == zstd::errc::corruption_detected`. `message` is the text from `ZSTD_getErrorString`. `zstd::orThrow` throws `std::system_error(code)`.

| `zstd::errc` | When |
|---|---|
| `prefix_unknown` | this is not zstd data (also zstd formats from before 0.8) |
| `srcSize_wrong` | `decompress`: `src` ends too early, or there is something else after the last frame; `compress`: `src` over `ZSTD_MAX_INPUT_SIZE` |
| `dstSize_tooSmall` | the result of `decompress` is longer than `maxSize`; sometimes also a damaged block, as in C |
| `corruption_detected` | the data is damaged |
| `checksum_wrong` | the checksum does not match or is missing |
| `dictionary_wrong` | the frame needs a dictionary (this wrapper does not support them) |
| `frameParameter_windowTooLarge` | the frame needs a window over 128 MiB (`Decompressor`) or over the limit of the format |
| `frameParameter_unsupported` | an unknown feature in the header of a frame |
| `noForwardProgress_destFull`, `noForwardProgress_inputEmpty` | 16 calls of `Decompressor` in a row in the middle of a frame without space in `out` or without data |
| `init_missing` | an object after a move or after an error |
| `memory_allocation` | zstd did not get memory |

The other values of `zstd::errc` are there to make it complete. There are no codes from 100 up: zstd marks them as unstable, and this API does not return them.

## 🔍 Differences from the C API

The wrapper returns exactly the same as the C API. The test checks this mostly on bad data: in 786283 cases (35106 of them end with an error) it compares the error code with the code from C, the counters and every byte of the result. It uses data cut in every place, every byte damaged, 3000 random damages, foreign data, many frames, "skippable" frames, a false size in the header, a `maxSize` limit too small by one, and wrong sequences of calls. The differences are there on purpose:

<details>
<summary><b>Show all 4 differences</b></summary>
<br>

1. **An object after an error.** In C the context is then undefined, and the next call is undefined behavior (`zstd.h`). The wrapper frees the context and returns `init_missing`.
2. **An object after a move** returns `init_missing`. C would read from `NULL`.
3. **`EndDirective` instead of `int`, `checksum` as `bool`.** Values that C rejects need a cast; after a cast they give the same error as C (`parameter_outOfBound`).
4. **`decompress` does not need a buffer of `maxSize` bytes.** The result and the error are the same as from `ZSTD_decompress` into such a buffer, with one exception: for some damaged blocks the answer of C depends on the size of the buffer (`corruption_detected` for a small one, `dstSize_tooSmall` for a big one). The wrapper starts with a small one, so it returns `corruption_detected`. In the test these are 3 cases of 32691.

</details>

## 🔧 For developers

<details>
<summary><b>Build and test</b></summary>
<br>

You need CMake 3.24 or newer and a compiler with C++17 or newer. CMake downloads zstd with FetchContent (git, the release tag from the first `GIT_TAG` in `CMakeLists.txt`) and builds a static library from its own CMake project, without programs, tests, dictionaries and threads. It also downloads two headers that replace missing types in C++17: [tl::expected](https://github.com/TartanLlama/expected) v1.3.1 and [span-lite](https://github.com/martinmoene/span-lite) v0.11.0. C++23 does not use them.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
```

```powershell
cmake --build build --config Release
```

```powershell
ctest --test-dir build -C Release --output-on-failure
```

</details>

<details>
<summary><b>CI</b></summary>
<br>

- **CI** (`.github/workflows/ci.yml`) builds the project and runs the tests on every push to `main` and every PR: GCC and Clang on Ubuntu, MSVC on Windows, in Debug and Release (C++23), GCC in C++17, and GCC with ASan and UBSan (leaks, double free, access outside a buffer, undefined behavior). After the tests it installs the package and builds `test/consumer` with `find_package`, like another project would.
- **Upstream** (`.github/workflows/upstream.yml`) checks every Monday if there is a newer zstd release tag. If yes, it updates the first `GIT_TAG`, builds, runs the tests and opens an issue `Upstream <tag>: tests passed/failed` with the result and a ready change for `CMakeLists.txt` (one issue for each release). You can also start it by hand (Actions → Upstream → Run workflow).

</details>

## 🚧 Limits

- Not supported: dictionaries, compression in many threads, advanced parameters (window, strategy, long distance matching, a declared size of the stream) and a `std::streambuf` adapter.
- `Decompressor` rejects frames with a window over 128 MiB (e.g. from `zstd --long=28`), like C without extra settings. `zstd::decompress` reads them, because it does not need a separate window.
- `Decompressor` allocates the window that the frame header asks for, so up to 128 MiB even for a few bytes of input.
- `zstd::Bytes` is a normal `std::vector`: when there is no memory for the result, it throws `std::bad_alloc`.

## 📄 License

zstd uses the BSD license or the GPLv2, you can choose (files `LICENSE` and `COPYING` in the zstd source), and it is linked statically here. The wrapper itself uses the MIT license (file `LICENSE`). The two C++17 headers installed with the package have their own licenses: tl::expected CC0, span-lite Boost Software License 1.0.

---

🤖 AI model used: Claude Opus 5.6 eXtra
