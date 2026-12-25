// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <limits>
#include <random>
#include <vector>
#include "media/capture_buffer.h"
#include "artifacts/screenshot_pixels.h"
#include "storage/storage_utf16.h"

using Bytes = std::vector<unsigned char>;

int main(int argc, char** argv) {
  const unsigned iterations = argc > 1 ? std::stoul(argv[1]) : 10000;
  assert(iterations && iterations <= 1000000);
  std::mt19937 random(0x6d656d31);
  size_t capture_cases = 0;
  for (unsigned iteration = 0; iteration < iterations; ++iteration) {
    {
      struct Rect {
        int x, y, width, height;
      };
      const int width = 1 + random() % 64, height = 1 + random() % 64;
      Bytes surface(size_t(width) * height * 4), retained;
      for (auto& byte : surface) byte = random();
      std::vector<Rect> dirty;
      assert(SuiteCutUpdateCapture(retained, surface.data(), width, height, 0, 0, dirty));
      for (unsigned paint = 0; paint < 8; ++paint) {
        const int x = random() % width, y = random() % height;
        const int w = 1 + random() % (width - x), h = 1 + random() % (height - y);
        dirty = {{x, y, w, h}};
        for (int row = y; row < y + h; ++row)
          for (int column = x * 4; column < (x + w) * 4; ++column)
            surface[size_t(row) * width * 4 + column] = random();
        if (paint == 7) dirty.push_back({-1, 0, 1, 1});
        assert(
            SuiteCutUpdateCapture(retained, surface.data(), width, height, width, height, dirty));
        assert(surface == retained);
        ++capture_cases;
      }
    }
    {
      std::string arbitrary;
      for (unsigned i = 0, count = random() % 512; i < count; ++i) arbitrary += char(random());
      const auto projected = suitecut::StorageJSONValidationProjection(arbitrary);
      assert(projected.size() == arbitrary.size());
      assert(suitecut::StorageJSONValidationProjection(projected) == projected);
      auto budget = std::make_shared<suitecut::ScreenshotByteBudget>();
      std::vector<std::shared_ptr<suitecut::ScreenshotByteBudget::Lease>> leases;
      size_t owned = 0;
      for (unsigned action = 0; action < 16; ++action) {
        const size_t bytes = random() % 8192;
        auto lease = budget->Reserve(bytes);
        assert(lease);  // No byte limit: every reservation is admitted.
        owned += bytes;
        leases.push_back(std::move(lease));
        assert(budget->Used() == owned);
        if (!leases.empty() && random() % 3 == 0) {
          const size_t remaining = random() % (leases.back()->bytes + 1);
          owned -= leases.back()->bytes - remaining;
          leases.back()->Shrink(remaining);
          assert(budget->Used() == owned);
        }
      }
      leases.clear();
      assert(budget->Used() == 0);
    }
  }
  std::printf(
      "PASS seed 0x6d656d31: %zu damage-model paints, %u storage and screenshot-budget schedules\n",
      capture_cases, iterations);
}
