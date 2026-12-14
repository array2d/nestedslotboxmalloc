#include <boost/interprocess/mem_algo/simple_seq_fit.hpp>
#include "../../boost-interprocess.hpp"

using Allocator = BoostAllocator<simple_seq_fit<mutex_family>>;
