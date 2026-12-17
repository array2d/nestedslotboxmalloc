struct Allocator {
    struct alignas(64) Region {
        pthread_mutex_t lock;
        size_t cursor;
    };
    static_assert(sizeof(Region) == 64);
#ifdef BITMAP_UNIT_BYTES
    static constexpr size_t unit = BITMAP_UNIT_BYTES;
#else
    static constexpr size_t unit = 8;
#endif
    size_t words = arena_bytes / unit / 64;
    size_t region_words = words / BITMAP_REGIONS;
    Region *regions = reinterpret_cast<Region *>(shared(sizeof(Region) * BITMAP_REGIONS));
    uint64_t *available = reinterpret_cast<uint64_t *>(shared(words * 16));
    uint64_t *starts = available + words;
    unsigned preferred;
#ifdef BITMAP_SUMMARY
    struct Run {
        unsigned prefix, suffix, longest;
    };
    Run *runs = reinterpret_cast<Run *>(shared(sizeof(Run) * words * 2));

    void refresh(size_t first, size_t last) {
        for (size_t word = first; word <= last; ++word) {
            uint64_t mask = available[word];
            unsigned longest = 0;
            if (mask == UINT64_MAX) longest = 64;
            else for (uint64_t remaining = mask; remaining; remaining &= remaining << 1) ++longest;
            runs[words + word] = {prefix(~mask), mask == UINT64_MAX ? 64u : unsigned(__builtin_clzll(~mask)), longest};
        }
        first += words;
        last += words;
        for (unsigned width = 64; width < region_words * 64; width *= 2) {
            first /= 2;
            last /= 2;
            for (size_t index = first; index <= last; ++index) {
                auto left = runs[2 * index], right = runs[2 * index + 1];
                runs[index] = {left.prefix == width ? width + right.prefix : left.prefix,
                               right.suffix == width ? width + left.suffix : right.suffix,
                               std::max({left.longest, right.longest, left.suffix + right.prefix})};
            }
        }
    }

    size_t locate(unsigned region, size_t length) const {
        size_t index = BITMAP_REGIONS + region;
        if (runs[index].longest < length) return SIZE_MAX;
        size_t first = region * region_words * 64;
        for (size_t half = region_words * 32; half >= 64; half /= 2) {
            index *= 2;
            if (runs[index].longest >= length) continue;
            if (runs[index].suffix + runs[index + 1].prefix >= length)
                return first + half - runs[index].suffix;
            first += half;
            ++index;
        }
        return find(first, first + 64, length);
    }
#endif

    void attach(unsigned rank, unsigned, unsigned) {
        preferred = rank % BITMAP_REGIONS;
        if (rank) return;
        std::memset(available, 255, words * 8);
#ifdef BITMAP_SUMMARY
        refresh(0, words - 1);
#endif
        pthread_mutexattr_t attributes;
        if (pthread_mutexattr_init(&attributes) ||
            pthread_mutexattr_setpshared(&attributes, PTHREAD_PROCESS_SHARED)) std::abort();
        for (unsigned index = 0; index < BITMAP_REGIONS; ++index)
            if (pthread_mutex_init(&regions[index].lock, &attributes)) std::abort();
        if (pthread_mutexattr_destroy(&attributes)) std::abort();
    }

    static unsigned prefix(uint64_t mask) {
        return mask ? __builtin_ctzll(mask) : 64;
    }

    size_t find(size_t first, size_t end, size_t length) const {
        size_t run = 0;
        while (first < end) {
            unsigned skip = first % 64;
            uint64_t mask = available[first / 64] >> skip;
            unsigned count = prefix(~mask);
            if (run + count >= length) return first - run;
            first += count;
            run += count;
            if (skip + count == 64) continue;
            first += std::min(prefix(mask >> count), 64 - skip - count);
            run = 0;
        }
        return SIZE_MAX;
    }

    void change(size_t first, size_t end, bool release) {
#ifdef BITMAP_SUMMARY
        size_t beginning = first / 64;
#endif
        while (first < end) {
            unsigned width = std::min(end - first, 64 - first % 64);
            uint64_t mask = (UINT64_MAX >> (64 - width)) << (first % 64);
            auto &word = available[first / 64];
            if (release) word |= mask;
            else word &= ~mask;
            first += width;
        }
#ifdef BITMAP_SUMMARY
        refresh(beginning, (end - 1) / 64);
#endif
    }

    uint64_t allocate(size_t size) {
        size_t length = (size + unit - 1) / unit;
        for (unsigned attempt = 0; attempt < BITMAP_REGIONS; ++attempt) {
            unsigned index = (preferred + attempt) % BITMAP_REGIONS;
            Region &region = regions[index];
            size_t base = index * region_words * 64;
            if (pthread_mutex_lock(&region.lock)) std::abort();
#ifdef BITMAP_SUMMARY
            size_t start = locate(index, length);
#else
            size_t end = base + region_words * 64;
            size_t start = find(base + region.cursor, end, length);
            if (start == SIZE_MAX && region.cursor) start = find(base, end, length);
#endif
            if (start != SIZE_MAX) {
                change(start, start + length, false);
                starts[start / 64] |= uint64_t{1} << (start % 64);
                region.cursor = start + length - base;
            }
            if (pthread_mutex_unlock(&region.lock)) std::abort();
            if (start != SIZE_MAX) return start * unit;
        }
        return UINT64_MAX;
    }

    size_t boundary(size_t first) const {
        size_t word = first / 64, limit = (word / region_words + 1) * region_words;
        uint64_t bit = uint64_t{1} << (first % 64);
        if (!(starts[word] & bit)) std::abort();
        uint64_t mask = (starts[word] | available[word]) & -(bit << 1);
        while (!mask && ++word < limit) mask = starts[word] | available[word];
        return word == limit ? limit * 64 : word * 64 + prefix(mask);
    }

    size_t inspect(uint64_t offset, bool release) {
        size_t first = offset / unit;
        Region &region = regions[first / 64 / region_words];
        if (pthread_mutex_lock(&region.lock)) std::abort();
        size_t end = boundary(first);
        if (release) {
            preferred = first / 64 / region_words;
            region.cursor = first % (region_words * 64);
            starts[first / 64] &= ~(uint64_t{1} << (first % 64));
            change(first, end, true);
        }
        if (pthread_mutex_unlock(&region.lock)) std::abort();
        return (end - first) * unit;
    }

#ifdef REPLAY_BITMAP
    template<class Size>
    void audit_holes(const uint64_t *offsets, size_t batch, unsigned epoch, size_t failed, Size size_at) const {
        if (!epoch) std::abort();
        std::vector<uint64_t> holes(words, UINT64_MAX), boundaries(words);
        for (size_t index = 0; index < batch; ++index) {
            if (index == failed) continue;
            size_t first = offsets[index] / 8;
            size_t length = size_at(index, epoch - (index > failed));
            boundaries[first / 64] |= uint64_t{1} << (first % 64);
            for (size_t slot = first; slot < first + (length + 7) / 8; ++slot) {
                uint64_t bit = uint64_t{1} << (slot % 64);
                if (!(holes[slot / 64] & bit)) std::abort();
                holes[slot / 64] &= ~bit;
            }
        }
        if (!std::equal(holes.begin(), holes.end(), available) ||
            !std::equal(boundaries.begin(), boundaries.end(), starts)) std::abort();
        size_t total = 0, longest = 0, run = 0;
        for (size_t slot = 0; slot < words * 64; ++slot) {
            if (slot % (region_words * 64) == 0) run = 0;
            if (holes[slot / 64] & (uint64_t{1} << (slot % 64))) {
                ++total;
                longest = std::max(longest, ++run);
            } else run = 0;
        }
        if (longest * 8 >= size_at(failed, epoch)) std::abort();
        dprintf(STDOUT_FILENO, "holes,%zu,%zu\n", total * 8, longest * 8);
    }
#endif

    unsigned char *body = shared(arena_bytes);
    void *address(uint64_t offset) { return body + offset; }
    void release(uint64_t offset, unsigned) { inspect(offset, true); }
    ~Allocator() {
        for (unsigned index = 0; index < BITMAP_REGIONS; ++index)
            if (pthread_mutex_destroy(&regions[index].lock)) std::abort();
    }
};
