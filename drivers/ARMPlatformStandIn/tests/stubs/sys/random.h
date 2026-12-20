#pragma once
#include <cstddef>
#include <cstdint>
#include <openssl/rand.h>
using u_int = unsigned int;
inline void read_random(void *buf, u_int n) { RAND_bytes(static_cast<unsigned char *>(buf), static_cast<int>(n)); }
