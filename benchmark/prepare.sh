set -euo pipefail

root=$(git rev-parse --show-toplevel)
destination="$root/build/benchmark-dependencies"
mkdir -p "$root/build"
mkdir "$destination"
cd "$destination"
mkdir packages objects mimalloc
apt-get download libboost1.74-dev=1.74.0-14ubuntu3 libtcmalloc-minimal4=2.9.1-0ubuntu3 libjemalloc2=5.2.1-4ubuntu1
for package in *.deb; do dpkg-deb -x "$package" packages; done

curl -fsSL https://raw.githubusercontent.com/spaskalev/buddy_alloc/a217813f7b518e3560b43fec087579780c6a593e/buddy_alloc.h -o buddy_alloc.h
mkdir cxlalloc lightning
curl -fsSL https://codeload.github.com/nwtnni/cxlalloc/tar.gz/eba659a27ebd580cc72069dfb0bce625ef0580ca | tar -xz --strip-components=1 -C cxlalloc
curl -fsSL https://codeload.github.com/nwtnni/lightning/tar.gz/15ac77b54fbbd5c503146c622ddf1084e6a45bfc | tar -xz --strip-components=1 -C lightning
sed -i '/^    "cxlalloc-recover",/d' cxlalloc/Cargo.toml
(cd cxlalloc && CARGO_NET_GIT_FETCH_WITH_CLI=true cargo +1.88.0 build --release -p cxlalloc-static)
sed -i 's/^#define MAX_NUM_OBJECTS 40000000$/#define MAX_NUM_OBJECTS 65536/' lightning/inc/memory.h
sed -i -e 's/i <= 40/i < 40/g' -e 's/= \&header_->memory_entries\[buddy_mem_entry_index\];/= buddy_mem_entry_index < 0 ? nullptr : \&header_->memory_entries[buddy_mem_entry_index];/g' lightning/src/malloc.cc
curl -fsSL https://codeload.github.com/bsc-pm/nos-v/tar.gz/f6ac6d3eb64b8fb73b8e76fc22ad609c48831d37 | tar -xz
curl -fsSL https://codeload.github.com/microsoft/mimalloc/tar.gz/d152301e379fd5040408a9a1f60b4b0db9811ab4 | tar -xz --strip-components=1 -C mimalloc
cmake -S mimalloc -B mimalloc/build -DCMAKE_BUILD_TYPE=Release -DMI_BUILD_TESTS=OFF -DMI_BUILD_STATIC=OFF -DMI_BUILD_OBJECT=OFF
cmake --build mimalloc/build --parallel
cc -std=c11 -O3 -march=native -DNDEBUG -DBUDDY_ALLOC_IMPLEMENTATION -x c -c buddy_alloc.h -o objects/buddy.o
for source in allocator log_disk malloc object_log; do
  g++ -std=gnu++17 -O3 -march=native -DNDEBUG -pthread -iquote lightning/inc -c "lightning/src/$source.cc" -o "objects/$source.o"
done
(
cd nos-v-*
: >config.h
gcc -std=gnu11 -mcx16 -pthread -D_GNU_SOURCE -O3 -march=native -DNDEBUG -I. -Iapi -Isrc/include -c src/memory/{slab,backbone}.c
)
cp nos-v-*/*.o objects/
