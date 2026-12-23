#pragma once

#include <array>
#include <complex>
#include <cstddef>
#include <list>
#include <stdexcept>
#include <utility>
#include <vector>

namespace Hadron
{
  // One cache per evaluation. The provider must keep its sink and
  // perambulator tensors alive, immutable and at stable addresses.
  // Entries hold only the transformed sink in sink-slot order. Source
  // tensors, allowed permutations and signs are applied after lookup.
  class PfaffianBaryonCache
  {
  public:
    using Tensor = std::vector<std::complex<double>>;

    explicit PfaffianBaryonCache(std::size_t max_bytes = 64u * 1024 * 1024)
      : budget(max_bytes) {}

    bool fits(const Tensor& sink) const
    {
      return !sink.empty() && sink.size() <= budget / sizeof(Tensor::value_type);
    }

    std::size_t hits() const { return hit_count; }
    std::size_t misses() const { return miss_count; }
    std::size_t size() const { return entries.size(); }
    std::size_t bytes() const { return payload; }

    // Call only if fits(sink). Consume the result before the next lookup,
    // which may evict it. A miss computes all three line products.
    template<class Build>
    const Tensor& get(const Tensor& sink, const std::array<const Tensor*, 3>& lines,
                      int dimension, Build&& build)
    {
      if (!fits(sink))
        throw std::invalid_argument("Pfaffian sink exceeds baryon cache budget");

      for (auto it = entries.begin(); it != entries.end(); ++it)
        if (it->sink == &sink && it->lines == lines && it->dimension == dimension)
        {
          entries.splice(entries.begin(), entries, it);
          ++hit_count;
          return entries.front().transformed;
        }

      // Bound both tensor payload and linear lookup cost for small bases.
      // Evict before building so the new output fits within the budget.
      const auto required = sink.size() * sizeof(Tensor::value_type);
      while (entries.size() >= 128 || payload > budget - required)
      {
        payload -= entries.back().transformed.size() * sizeof(Tensor::value_type);
        entries.pop_back();
      }
      Entry entry{&sink, lines, dimension, {}};
      build(entry.transformed);
      if (entry.transformed.size() != sink.size())
        throw std::logic_error("Wrong transformed Pfaffian sink size");
      entries.push_front(std::move(entry));
      payload += required;
      ++miss_count;
      return entries.front().transformed;
    }

  private:
    struct Entry
    {
      const Tensor* sink;
      std::array<const Tensor*, 3> lines;
      int dimension;
      Tensor transformed;
    };

    std::list<Entry> entries;
    std::size_t budget;
    std::size_t payload = 0;
    std::size_t hit_count = 0;
    std::size_t miss_count = 0;
  };
}
