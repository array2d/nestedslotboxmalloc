static unsigned char *control_memory(size_t bytes) {
    void *memory = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) std::abort();
    return static_cast<unsigned char *>(memory);
}

[[maybe_unused]] static unsigned char *shared(size_t bytes) {
    constexpr size_t reservation = size_t{7} << 40;
    static auto *base = static_cast<unsigned char *>(mmap(nullptr, reservation, PROT_NONE,
                                                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    static size_t used = 0;
    size_t extent = (bytes + 65535) & ~size_t{65535};
    if (base == MAP_FAILED || extent > reservation - used) std::abort();
    auto *start = base + used;
    used += extent;
    if (mmap(start, bytes, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_SHARED | MAP_ANONYMOUS, -1, 0) != start)
        std::abort();
    return start;
}
