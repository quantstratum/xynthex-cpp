// SPDX-License-Identifier: MIT

#pragma once

#include <cstdlib>
#include <iostream>

#define CHECK(expr)                                                                         \
  do {                                                                                      \
    if (!(expr)) {                                                                          \
      std::cerr << "CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " #expr << "\n"; \
      std::exit(1);                                                                         \
    }                                                                                       \
  } while (false)
