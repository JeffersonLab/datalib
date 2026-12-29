#pragma once

#include <datalib/superb/pfaffian_dense.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace Hadron::pfaffian_detail
{
  // Bit 4*i+j describes a whole dense (spin i, spin j) mode block.
  // Products propagate possible support. Numerical cancellations can only
  // make the true support smaller.
  struct SpinBlocks
  {
    using Mask = std::uint16_t;
    static constexpr Mask full = 0xffff;

    static Mask support(const Tensor& x, int n)
    {
      if (n <= 0 || n > std::numeric_limits<int>::max() / n || x.size() != std::size_t(n)*n)
        throw std::invalid_argument("Invalid spin matrix shape");
      if (n % 4) return full;
      const int modes = n/4;
      Mask result = 0;
      for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
        {
          const auto* block = x.data() + (i*n+j)*modes;
          bool active = false;
          for (int r = 0; r < modes && !active; ++r)
            for (int c = 0; c < modes; ++c)
              active |= block[r*n+c] != Complex{};
          if (active) result |= bit(i,j);
        }
      return result;
    }

    static constexpr Mask transpose(Mask a)
    {
      Mask result = 0;
      for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
          if (a & bit(i,j)) result |= bit(j,i);
      return result;
    }

    static constexpr Mask product(Mask a, Mask b)
    {
      Mask result = 0;
      for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 4; ++k)
          if (a & bit(i,k)) result |= row(b,k) << (4*i);
      return result;
    }

    // Count (i,k,j) triples in units of one cubic mode-block product.
    static constexpr std::size_t cost(Mask a, Mask b, Mask out)
    {
      std::size_t count = 0;
      for (int i = 0; i < 4; ++i)
        for (int k = 0; k < 4; ++k)
          if (a & bit(i,k)) count += std::popcount(row(b,k) & row(out,i));
      return count;
    }

    static void multiply(const Tensor& a, const Tensor& b, Tensor& out, int n,
                         Mask left, Mask right, Mask wanted)
    {
      if (n <= 0 || n % 4 || n > std::numeric_limits<int>::max() / n ||
          a.size() != std::size_t(n)*n || b.size() != a.size() || &out == &a || &out == &b)
        throw std::invalid_argument("Invalid spin product shape or aliased output");
      const int modes = n/4;
      const Mask bt = transpose(right);
      std::array<std::array<unsigned,4>,4> inner{};
      for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
          if (wanted & bit(i,j)) inner[i][j] = row(left,i) & row(bt,j);

      // Adjacent output panels with identical contracted spins share one
      // GEMM per contiguous run of k. Keep the original row stride throughout.
      out.resize(a.size());
      for (int i = 0, endRow; i < 4; i = endRow)
      {
        endRow = i+1;
        while (endRow < 4 && inner[i] == inner[endRow]) ++endRow;
        const int rows = (endRow-i)*modes;
        for (int j = 0, endCol; j < 4; j = endCol)
        {
          const unsigned spins = inner[i][j];
          endCol = j+1;
          while (endCol < 4 && inner[i][endCol] == spins) ++endCol;
          const int cols = (endCol-j)*modes;
          auto* z = out.data() + (i*n+j)*modes;
          if (!spins)
          {
            for (int r = 0; r < rows; ++r) std::fill_n(z + r*n, cols, Complex{});
            continue;
          }
          bool first = true;
          for (int k = 0; k < 4; )
          {
            if (!(spins & (1u << k))) { ++k; continue; }
            const int start = k++;
            while (k < 4 && (spins & (1u << k))) ++k;
            const int depth = (k-start)*modes;
            const auto* x = a.data() + (i*n+start)*modes;
            const auto* y = b.data() + (start*n+j)*modes;
#ifdef SUPERBBLAS_USE_CBLAS
            const Complex one{1.}, beta{first ? 0. : 1.};
            cblas_zgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans, rows, cols, depth,
                        &one, x, n, y, n, &beta, z, n);
#else
            for (int r = 0; r < rows; ++r)
            {
              if (first) std::fill_n(z + r*n, cols, Complex{});
              for (int s = 0; s < depth; ++s)
                for (int c = 0; c < cols; ++c)
                  z[r*n+c] += x[r*n+s] * y[s*n+c];
            }
#endif
            first = false;
          }
        }
      }
    }

  private:
    static constexpr Mask bit(int i, int j) { return Mask(1u << (4*i+j)); }
    static constexpr unsigned row(Mask a, int i) { return (a >> (4*i)) & 15u; }
  };
}
