#ifdef _WIN32
#include <windows.h> // its min/max macros (no NOMINMAX here) must not break the header
#endif
#include <zstd.hpp>

int main()
{
    const zstd::Bytes data(1000, 'x');
    const auto packed = zstd::compress(data);
    if (!packed)
        return 1;
    const auto back = zstd::decompress(*packed, data.size());
    return back && *back == data ? 0 : 1;
}
