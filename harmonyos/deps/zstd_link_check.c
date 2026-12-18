#include <string.h>
#include <zstd.h>

#if !defined(__OHOS__) || !defined(__aarch64__) || ZSTD_VERSION_NUMBER != 10507
#error Expected OHOS arm64 and zstd 1.5.7
#endif

/* Exercise the API surface used by runtime/net/room.c when linking the archive. */
int zstd_link_check(void)
{
    static const char sample[] = "OHOS zstd link check";
    char compressed[256], restored[sizeof(sample)];
    if (ZSTD_compressBound(sizeof(sample)) > sizeof(compressed)) return 1;
    size_t n = ZSTD_compress(compressed, sizeof(compressed), sample, sizeof(sample),
                             ZSTD_CLEVEL_DEFAULT);
    if (ZSTD_isError(n) || ZSTD_getFrameContentSize(compressed, n) != sizeof(sample))
        return 2;
    size_t size = ZSTD_decompress(restored, sizeof(restored), compressed, n);
    if (ZSTD_isError(size) || size != sizeof(sample)) return 3;
    return memcmp(sample, restored, size) != 0;
}
