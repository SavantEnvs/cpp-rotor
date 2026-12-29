// Fuzz harness for the sha512 example (examples/thread/sha512.cpp): the legacy `sha512 @@` target
// converted to in-process, so it is instrumented. The example's own main() is run unmodified
// (renamed by the preprocessor) on a temp file holding the input; the first input byte picks the
// read block size, the rest is the file content (so multi-chunk continuation messages happen).
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>

#define main sha512_example_main
#include "../examples/thread/sha512.cpp"
#undef main

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 1) return -1;
    const char *tmp = getenv("TMPDIR");
    std::string path = std::string(tmp && *tmp ? tmp : "/tmp") + "/sha512-fuzz-XXXXXX";
    int fd = mkstemp(path.data());
    if (fd < 0) return -1;
    size_t off = 1;
    while (off < size) {
        ssize_t w = write(fd, data + off, size - off);
        if (w <= 0) break;
        off += static_cast<size_t>(w);
    }
    close(fd);
    std::string block = std::to_string(1 + data[0]);
    char prog[] = "sha512";
    char *argv[] = {prog, path.data(), block.data(), nullptr};
    shutdown_flag = false;
    sha512_example_main(3, argv);
    unlink(path.c_str());
    return 0;
}
