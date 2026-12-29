#pragma once

// Exact signed determinant summed over spin and distillation indices.
// Both serial Redstar and Chroma instantiate these operations with their
// own SUPERBBLAS configuration. No ADAT or QDP++ types cross this interface.
#include <datalib/superb/superb_aux.h>
#include <datalib/superb/pfaffian_baryon_cache.h>
#include <datalib/graph/corr_pfaffian.h>
#if defined(SUPERBBLAS_USE_CBLAS) && !defined(SUPERBBLAS_USE_MKL)
#include <superbblas/cblas.h>
#endif
#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <stdexcept>
#include <complex>
#include <vector>

namespace Hadron
{
  // Non-owning row-major views. The first three rows/columns are baryon
  // slots, if present. Each subsequent pair belongs to a meson [bar,q].
  // Null lines are structural zeros, fixed before any flavor conversion.
  struct PfaffianBlocks
  {
    using Tensor = std::vector<std::complex<double>>;
    int dimension = 0;
    int sign = 1;
    const Tensor* baryon = nullptr;
    const Tensor* antibaryon = nullptr;
    std::vector<const Tensor*> mesons;
    std::vector<std::vector<const Tensor*>> lines;
  };

  namespace pfaffian_detail
  {
    // Conversion labels a permitted line. It must never create a pairing.
    inline char lineFlavor(char flavor, const CorrPfaffianHeader& h)
    {
      if (flavor == 'u' || flavor == 'd')
      {
        if (h.convert_ud_to_strange) return 's';
        if (h.convert_ud_to_light) return 'l';
      }
      return flavor;
    }

    inline std::vector<int> fieldSlots(const PfaffianWord& word, int id, int rank)
    {
      std::vector<int> slots(rank, -1);
      for (int i = 0; i < word.prod.size(); ++i)
      {
        const auto& q = word.prod[i].quark_num;
        if (q.hadron_num != id) continue;
        int& slot = slots.at(q.slot_num - 1);
        if (slot != -1) throw std::invalid_argument("Repeated Pfaffian tensor slot");
        slot = i;
      }
      if (std::find(slots.begin(), slots.end(), -1) != slots.end())
        throw std::invalid_argument("Missing Pfaffian tensor slot");
      return slots;
    }

    // Reorder the determinant to match the tensor axes, retaining the
    // permutation sign. Each occurrence must bind to precisely one slot.
    inline std::vector<int> order(const std::vector<int>& fields, const std::vector<int>& original,
                           int& sign)
    {
      auto sorted = fields;
      std::sort(sorted.begin(), sorted.end());
      if (sorted != original)
        throw std::invalid_argument("Pfaffian fields do not match the tensor slots");
      std::vector<int> result;
      for (int field : fields)
      {
        int index = std::lower_bound(original.begin(), original.end(), field) - original.begin();
        for (int prev : result)
          if (prev > index) sign = -sign;
        result.push_back(index);
      }
      return result;
    }

    using Complex = std::complex<double>;
    using Tensor = PfaffianBlocks::Tensor;

    // A bare pion can be a permutation of four dense mode blocks. Check the
    // actual spin-major matrix, since a projected sum can lose this property.
    // Leave out unchanged if ordinary dense multiplication is needed.
    inline bool spinMultiply(const Tensor& a, const Tensor& b, Tensor& out, int n, bool sparseLeft)
    {
      if (n <= 0 || n % 4 || n > std::numeric_limits<int>::max() / n ||
          a.size() != std::size_t(n) * n || b.size() != a.size() || &out == &a || &out == &b)
        return false;
      const int modes = n / 4;
      const auto& sparse = sparseLeft ? a : b;
      std::array<int, 4> column{-1, -1, -1, -1};
      std::array<bool, 4> used{};
      for (int i = 0; i < 4; ++i)
      {
        for (int j = 0; j < 4; ++j)
        {
          const auto* block = sparse.data() + (i*n + j)*modes;
          bool active = false;
          for (int r = 0; r < modes && !active; ++r)
            for (int k = 0; k < modes; ++k)
              active |= block[r*n + k] != Complex{};
          if (!active) continue;
          if (column[i] != -1 || used[j]) return false;
          column[i] = j;
          used[j] = true;
        }
        if (column[i] == -1) return false;
      }

      // Write four disjoint row or column panels directly, with the original
      // row stride n. The dense operand and result retain all 16 spin blocks.
      out.resize(a.size());
      const int rows = sparseLeft ? modes : n, cols = sparseLeft ? n : modes;
      for (int i = 0; i < 4; ++i)
      {
        const int row = i*modes, col = column[i]*modes;
        const auto* x = a.data() + (sparseLeft ? row*n + col : row);
        const auto* y = b.data() + (sparseLeft ? col*n : row*n + col);
        auto* z = out.data() + (sparseLeft ? row*n : col);
#ifdef SUPERBBLAS_USE_CBLAS
        const Complex one{1.}, zero{};
        cblas_zgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans, rows, cols, modes,
                    &one, x, n, y, n, &zero, z, n);
#else
        for (int r = 0; r < rows; ++r)
        {
          std::fill_n(z + r*n, cols, Complex{});
          for (int k = 0; k < modes; ++k)
            for (int c = 0; c < cols; ++c)
              z[r*n + c] += x[r*n + k] * y[k*n + c];
        }
#endif
      }
      return true;
    }

    // One CPU component, lexicographic storage. For a rank-3 tensor we
    // collapse the two spectator indices into j and rotate the new leg
    // to the end, e.g. B[abc] P[ai] -> B'[bci].
    inline void multiply(const Tensor& a, const Tensor& b, Tensor& c, int n,
                  bool rotate = false, double alpha = 1., double beta = 0.)
    {
      const int m = rotate ? n * n : n;
      const superbblas::Coor<2> da{n, m}, db{n, n}, dc{m, n};
      const superbblas::PartitionItem<2> pa{{{}, da}}, pb{{{}, db}}, pc{{{}, dc}};
      const auto ctx = superbblas::createCpuContext();
      const Complex *x = a.data(), *y = b.data();
      c.resize(std::size_t(m) * n);
      Complex* z = c.data();
      superbblas::contraction(Complex(alpha), &pa, {}, da, da, 1,
          rotate ? "ij" : "ji", false, &x, &ctx,
          &pb, {}, db, db, 1, "ik", false, &y, &ctx,
          Complex(beta), &pc, {}, dc, dc, 1, "jk", &z, &ctx, superbblas::SlowToFast);
    }

    // In a determinant permutation each meson either lies on an open
    // baryon line or belongs to a closed cycle. Keep polynomial coefficients
    // indexed by the subset of mesons used, so no index can be used twice.
    class Minors
    {
      const PfaffianBlocks& b;
      PfaffianBaryonCache* cache;
      const int n, offset, size;
      const unsigned subsets;
      struct Path
      {
        Tensor sum;
        bool ready = false;
      };
      std::vector<Path> paths;
      std::vector<Complex> loops;

      // Sum all paths row -> column through exactly 'mask'. Inserting a
      // meson into a line is one transposition, hence the minus sign.
      const Tensor* path(int row, int column, unsigned mask)
      {
        if (!mask)
          return b.lines[row][column];
        auto& entry = paths[(row * size + column) * subsets + mask];
        if (!entry.ready)
        {
          for (unsigned bits = mask; bits; bits &= bits - 1)
          {
            const int i = std::countr_zero(bits);
            const auto* first = b.lines[row][offset + i];
            if (!first) continue;
            const auto* rest = path(offset + i, column, mask ^ (1u << i));
            if (!rest) continue;
            Tensor tmp;
            multiply(*first, *b.mesons[i], tmp, n);
            multiply(tmp, *rest, entry.sum, n, false, -1., entry.sum.empty() ? 0. : 1.);
          }
          entry.ready = true;
        }
        return entry.sum.empty() ? nullptr : &entry.sum;
      }

      // Anchor the cycle at its lowest-numbered member. The remaining
      // vertices form a smaller principal minor, including the empty one.
      void closedMinors()
      {
        loops[0] = 1.;
        for (unsigned mask = 1; mask < subsets; ++mask)
        {
          const int i = std::countr_zero(mask);
          const unsigned others = mask & (mask - 1);
          const auto& m = *b.mesons[i];
          for (unsigned s = others; ; s = (s - 1) & others)
          {
            if (const auto* p = path(offset + i, offset + i, s))
            {
              Complex trace{};
              for (std::size_t a = 0; a < n; ++a)
                for (std::size_t q = 0; q < n; ++q)
                  trace += m[a*n + q] * (*p)[q*n + a];
              loops[mask] += trace * loops[others ^ s];
            }
            if (!s) break;
          }
        }
      }

      // Include all disconnected cycles on mesons left over from the
      // three open paths. Linearity allows the sum before the last product.
      Tensor lastLine(int column, unsigned mask)
      {
        Tensor sum;
        for (unsigned s = mask; ; s = (s - 1) & mask)
        {
          if (const auto* p = path(2, column, s))
          {
            sum.resize(p->size());
            for (std::size_t i = 0; i < sum.size(); ++i)
              sum[i] += loops[mask ^ s] * (*p)[i];
          }
          if (!s) break;
        }
        return sum;
      }

      // Without meson insertions each sink slot can use a single cached
      // perambulator for all its allowed source slots. Different sink
      // slots may use different masses. Null entries mark forbidden pairs.
      bool canReuseBaryon() const
      {
        if (!b.mesons.empty()) return false;
        for (const auto& row : b.lines)
        {
          const Tensor* line = nullptr;
          for (const auto* p : row)
          {
            if (!p) continue;
            if (line && p != line) return false;
            line = p;
          }
        }
        return true;
      }

      // The three transformed axes are in sink-slot order. Match each
      // to its source slot without conjugating the creation tensor again.
      Complex signedSource(const Tensor& transformed, const std::array<int, 3>& perm) const
      {
        const int parity = (perm[1] == (perm[0] + 1) % 3) ? 1 : -1;
        Complex value{};
        for (std::size_t i = 0; i < n; ++i)
          for (std::size_t j = 0; j < n; ++j)
            for (std::size_t k = 0; k < n; ++k)
            {
              const std::size_t indices[] = {i, j, k};
              const auto ij = indices[perm[0]] * n + indices[perm[1]];
              value += transformed[ij*n + indices[perm[2]]] * (*b.antibaryon)[(i*n + j)*n + k];
            }
        return double(parity) * value;
      }

    public:
      explicit Minors(const PfaffianBlocks& blocks, PfaffianBaryonCache* cache = nullptr)
        : b(blocks), cache(cache), n(b.dimension), offset(b.baryon ? 3 : 0),
          size(offset + b.mesons.size()), subsets(1u << b.mesons.size()),
          paths(size * size * subsets), loops(subsets)
      {}

      Complex evaluate()
      {
        return evaluate([](const Tensor& a, const Tensor& p, Tensor& out, int dim) {
          multiply(a, p, out, dim, true);
        });
      }

      template<class ApplyLine>
      Complex evaluate(ApplyLine&& applyLine)
      {
        closedMinors();
        const unsigned all = subsets - 1;
        if (!offset)
          return loops[all];

        // The remaining minor is 3 by 3. Its six signed products connect
        // the baryon slots, with no conjugation of creation tensors here.
        Complex result{};
        Tensor first, second, third;
        const auto transform = [&](const Tensor& x, const Tensor& y, const Tensor& z,
                                   Tensor& out, bool start) {
          if (start) applyLine(*b.baryon, x, first, n);
          applyLine(first, y, second, n);
          applyLine(second, z, out, n);
        };
        const bool reuse = canReuseBaryon();
        const Tensor* transformed = nullptr;
        std::array<int, 3> perm{0, 1, 2};
        do
        {
          // Only the final source contraction differs between allowed
          // permutations. Cache the transformed sink before any signs,
          // source coefficients or term weights have been applied.
          if (reuse)
          {
            const std::array<const Tensor*, 3> lines{
                b.lines[0][perm[0]], b.lines[1][perm[1]], b.lines[2][perm[2]]};
            if (!lines[0] || !lines[1] || !lines[2]) continue;
            if (!transformed)
            {
              const auto build = [&](Tensor& out) {
                transform(*lines[0], *lines[1], *lines[2], out, true);
              };
              if (cache && cache->fits(*b.baryon))
                transformed = &cache->get(*b.baryon, lines, n, build);
              else
              {
                build(third);
                transformed = &third;
              }
            }
            result += signedSource(*transformed, perm);
            continue;
          }
          std::vector<Tensor> last(subsets);
          for (unsigned s = 0; s < subsets; ++s)
            last[s] = lastLine(perm[2], s);
          for (unsigned s = 0; s < subsets; ++s)
          {
            const auto* x = path(0, perm[0], s);
            if (!x) continue;
            bool started = false;
            const unsigned remaining = all ^ s;
            for (unsigned t = remaining; ; t = (t - 1) & remaining)
            {
              const auto& z = last[remaining ^ t];
              const auto* y = path(1, perm[1], t);
              if (y && !z.empty())
              {
                transform(*x, *y, z, third, !started);
                started = true;
                result += signedSource(third, perm);
              }
              if (!t) break;
            }
          }
        } while (std::next_permutation(perm.begin(), perm.end()));
        return result;
      }
    };
  }

  // With a cache, the baryon and line tensors must remain alive and
  // unchanged until the cache is cleared or destroyed.
  inline std::complex<double> contractPfaffianBlocks(
      const PfaffianBlocks& b, PfaffianBaryonCache* cache = nullptr)
  {
    if (!b.sign) return {};
    if (b.dimension <= 0 || b.mesons.size() > 4 || bool(b.baryon) != bool(b.antibaryon))
      throw std::invalid_argument("Expected up to four mesons and at most one baryon pair");
    const std::size_t n = b.dimension, count = b.mesons.size() + (b.baryon ? 3 : 0);
    if (n > std::numeric_limits<int>::max() / n)
      throw std::invalid_argument("Pfaffian dimension exceeds SUPERBBLAS index range");
    if (b.baryon && (b.baryon->size() != n*n*n || b.antibaryon->size() != n*n*n))
      throw std::invalid_argument("Wrong baryon tensor size");
    for (const auto* m : b.mesons)
      if (!m || m->size() != n*n)
        throw std::invalid_argument("Wrong meson tensor size");
    if (b.lines.size() != count)
      throw std::invalid_argument("Wrong Pfaffian row count");
    for (const auto& row : b.lines)
    {
      if (row.size() != count)
        throw std::invalid_argument("Wrong Pfaffian column count");
      for (const auto* p : row)
        if (p && p->size() != n*n)
          throw std::invalid_argument("Wrong perambulator size");
    }
    return double(b.sign) * pfaffian_detail::Minors(b, cache).evaluate();
  }

  // Data supplies dimension(), elemental(vertex,time) and
  // propagator(flavor,t_quark,t_antiquark). Returned tensors must stay
  // valid through this call, or for the cache lifetime when provided.
  // Absolute lattice times use 1-based points.
  template<class Data>
  std::complex<double> evaluatePfaffianTerm(const PfaffianTerm& term,
      const Datalib::Model::Array1dO<int>& times, const CorrPfaffianHeader& h, Data& data,
      PfaffianBaryonCache* cache = nullptr)
  {
    const auto& plan = term.pairing;
    if (!plan.sign) return {};
    const auto& word = term.word;
    PfaffianBlocks blocks;
    blocks.dimension = data.dimension();
    blocks.sign = plan.sign;
    std::vector<int> rows, columns, time(word.prod.size());
    for (const auto& [id, vertex] : word.vertices)
    {
      const auto& [v, point] = vertex;
      if (point < 1 || point > times.size() || (v.type != 'B' && v.type != 'M'))
        throw std::invalid_argument("Expected a baryon or meson at a valid point");
      const auto* tensor = &data.elemental(v, times[point]);
      const auto slots = pfaffian_detail::fieldSlots(word, id, v.type == 'B' ? 3 : 2);
      for (const int i : slots) time[i] = times[point];
      if (v.type == 'B')
      {
        auto& b = v.creation_op ? blocks.antibaryon : blocks.baryon;
        if (b) throw std::invalid_argument("Multiple baryon pairs unsupported");
        b = tensor;
        auto& fields = v.creation_op ? columns : rows;
        fields.insert(fields.begin(), slots.begin(), slots.end());
      }
      else
      {
        blocks.mesons.push_back(tensor);
        columns.push_back(slots[0]);
        rows.push_back(slots[1]);
      }
    }
    const auto r = pfaffian_detail::order(rows, plan.rows, blocks.sign);
    const auto c = pfaffian_detail::order(columns, plan.columns, blocks.sign);
    blocks.lines.resize(rows.size());
    for (std::size_t i = 0; i < rows.size(); ++i)
    {
      const char flavor = pfaffian_detail::lineFlavor(word.prod[rows[i]].flavor, h);
      const auto& allowed = plan.allowed_columns.at(r[i]);
      for (std::size_t j = 0; j < columns.size(); ++j)
      {
        const bool match = std::binary_search(allowed.begin(), allowed.end(), c[j]);
        blocks.lines[i].push_back(match ?
            &data.propagator(flavor, time[rows[i]], time[columns[j]]) : nullptr);
      }
    }
    return term.weight * contractPfaffianBlocks(blocks, cache);
  }
}
