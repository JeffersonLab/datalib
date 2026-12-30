#pragma once

#include <datalib/superb/pfaffian_dense.h>
#include <map>
#include <memory>
#include <utility>

namespace Hadron
{
  // Prepare one correlator, once for its entire time window. The input map
  // must outlive this object. Only the meson case needs a cross-term sum.
  class PfaffianSum
  {
    friend class PfaffianMesonBatch;
    friend class PfaffianBaryonBatch;
    friend class PfaffianMesonEndpoints;
    using Complex = std::complex<double>;
    using Tensor = PfaffianBlocks::Tensor;
    using Times = Datalib::Model::Array1dO<int>;
    using Cycle = std::vector<int>;    // oriented sequence of node IDs
    using Product = std::vector<int>;  // sorted multiset of trace IDs

    static constexpr int maxMesons = 8;

    // The incoming line ends at this meson's barred slot. The outgoing
    // line starts at its quark slot and carries the converted mass label.
    struct Node
    {
      HadronDispVertex_t vertex;
      int point;
      char flavor;
      bool operator==(const Node&) const = default;
    };

    // The same signed Clebsch-Gordan weights can reach one trace product
    // in many different orders. Compensate each component before the zero
    // test so exact cancellations survive without an absolute cutoff.
    struct Coefficient
    {
      double re = 0., im = 0., re_error = 0., im_error = 0.;

      static void add(double x, double& sum, double& error)
      {
        const double t = sum + x;
        error += std::abs(sum) >= std::abs(x) ? (sum - t) + x : (x - t) + sum;
        sum = t;
      }

      void operator+=(Complex x)
      {
        add(x.real(), re, re_error);
        add(x.imag(), im, im_error);
      }

      Complex value() const { return {re + re_error, im + im_error}; }
    };

    const PfaffianCorrelator& corr;
    const CorrPfaffianHeader& header;
    bool mesons = true;
    std::vector<Node> nodes;
    std::vector<Cycle> traces;
    std::vector<std::pair<Product, Complex>> products;
    std::size_t pairings = 0, collected = 0;

    // Build the signed polynomial in directed traces. A rotation leaves
    // a trace unchanged. Reversal generally does not. Distinct copies of
    // the same meson remain distinct slots until a permutation is complete.
    void collect()
    {
      std::map<Cycle, int> trace_ids;
      std::map<Product, Coefficient> coefficients;
      forEachPfaffianTerm(corr, [&](const PfaffianTerm& term) {
        const auto& p = term.pairing;
        if (!p.sign) return;
        const auto& w = term.word;
        const int n = int(w.vertices.size());
        if (n < 1 || n > maxMesons)
          throw std::invalid_argument("Expected one to eight meson vertices");
        std::vector<int> ids, rows, cols;
        for (const auto& [id, v] : w.vertices)
        {
          const auto slots = pfaffian_detail::fieldSlots(w, id, 2);
          cols.push_back(slots[0]);
          rows.push_back(slots[1]);
          Node node{v.first, v.second, pfaffian_detail::lineFlavor(w.prod[slots[1]].flavor, header)};
          auto it = std::find(nodes.begin(), nodes.end(), node);
          ids.push_back(int(it - nodes.begin()));
          if (it == nodes.end()) nodes.push_back(std::move(node));
        }

        int sign = p.sign;
        const auto r = pfaffian_detail::order(rows, p.rows, sign);
        const auto c = pfaffian_detail::order(cols, p.columns, sign);
        std::array<unsigned, maxMesons> mask{};
        for (int i = 0; i < n; ++i)
        {
          const auto& allowed = p.allowed_columns.at(r[i]);
          for (int j = 0; j < n; ++j)
            if (std::binary_search(allowed.begin(), allowed.end(), c[j]))
              mask[i] |= 1u << j;
        }

        // A permutation contributes the product of its cycles. Walk only
        // allowed columns. Its parity is (-1)^(n - number of cycles).
        std::array<int, maxMesons> perm{};
        const auto expand = [&](auto&& self, int row, unsigned used) -> void {
          if (row < n)
          {
            for (unsigned bits = mask[row] & ~used; bits; bits &= bits - 1)
            {
              perm[row] = std::countr_zero(bits);
              self(self, row + 1, used | (1u << perm[row]));
            }
            return;
          }
          ++pairings;
          Product product;
          for (unsigned left = used; left; )
          {
            Cycle cycle;
            const int start = std::countr_zero(left);
            int j = start;
            do
            {
              cycle.push_back(ids[j]);
              left ^= 1u << j;
              j = perm[j];
            } while (j != start);
            Cycle key = cycle;
            for (int k = 1; k < int(cycle.size()); ++k)
            {
              std::rotate(cycle.begin(), cycle.begin() + 1, cycle.end());
              if (cycle < key) key = cycle;
            }
            const auto it = trace_ids.try_emplace(std::move(key), int(trace_ids.size())).first;
            product.push_back(it->second);
          }
          std::sort(product.begin(), product.end());
          const int parity = (n - int(product.size())) % 2 ? -1 : 1;
          coefficients[product] += double(sign * parity) * term.weight;
        };
        expand(expand, 0, 0);
      });

      // Compact away exact zeros before requesting any numerical data.
      collected = coefficients.size();
      std::vector<const Cycle*> cycles(trace_ids.size());
      for (const auto& [cycle, id] : trace_ids) cycles[id] = &cycle;
      std::vector<int> remap(cycles.size(), -1);
      for (const auto& [product, weight] : coefficients)
        if (weight.value() != Complex{})
        {
          Product compact;
          for (int id : product)
          {
            if (remap[id] < 0)
            {
              remap[id] = int(traces.size());
              traces.push_back(*cycles[id]);
            }
            compact.push_back(remap[id]);
          }
          products.emplace_back(std::move(compact), weight.value());
        }
    }

    // Tr(A B) is a bilinear dot product. Split a cycle into two paths of
    // length <= 4, sharing repeated prefixes within this time slice.
    template<class Data>
    Complex evaluateMesons(const Times& times, Data& data) const
    {
      using Matrix = std::shared_ptr<const Tensor>;
      const int n = data.dimension();
      if (n < 1 || n > std::numeric_limits<int>::max() / n)
        throw std::invalid_argument("Invalid Pfaffian meson dimension");
      const std::size_t volume = std::size_t(n)*n;
      const std::size_t limit = (64u << 20) / sizeof(Complex) / volume;
      std::map<Cycle, Matrix> cache;
      std::vector<int> time;
      for (const auto& node : nodes)
      {
        if (node.point < 1 || node.point > times.size())
          throw std::invalid_argument("Invalid meson time point");
        time.push_back(times[node.point]);
      }

      // For M_i P_ij only the destination time is needed from node j.
      // Quark flavor and all other vertex labels are part of i's ID.
      const auto path = [&](auto&& self, const int* ids, int len, int end) -> Matrix {
        Cycle key(ids, ids + len);
        key.push_back(end);
        if (auto it = cache.find(key); it != cache.end()) return it->second;
        auto result = std::make_shared<Tensor>();
        if (len == 1)
        {
          const auto& node = nodes[*ids];
          const int t = time[*ids];
          const auto& m = data.elemental(node.vertex, t);
          const auto& p = data.propagator(node.flavor, t, end);
          if (m.size() != volume || p.size() != volume)
            throw std::invalid_argument("Invalid meson or perambulator shape");
          pfaffian_detail::multiply(m, p, *result, n);
        }
        else
        {
          const auto a = self(self, ids, len - 1, time[ids[len - 1]]);
          const auto b = self(self, ids + len - 1, 1, end);
          pfaffian_detail::multiply(*a, *b, *result, n);
        }
        if (cache.size() < limit) cache.emplace(std::move(key), result);
        return result;
      };

      std::vector<Complex> values;
      for (const auto& cycle : traces)
      {
        const int length = int(cycle.size()), split = (length + 1) / 2;
        const auto a = path(path, cycle.data(), split, time[cycle[split % length]]);
        Complex trace{};
        if (length == 1)
        {
          for (int i = 0; i < n; ++i) trace += (*a)[i*n + i];
        }
        else
        {
          const auto b = path(path, cycle.data() + split, length - split, time[cycle[0]]);
          for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j)
              trace += (*a)[i*n + j] * (*b)[j*n + i];
        }
        values.push_back(trace);
      }
      Complex sum{};
      for (const auto& [product, weight] : products)
      {
        Complex value = weight;
        for (int id : product) value *= values[id];
        sum += value;
      }
      return sum;
    }

  public:
    PfaffianSum(const PfaffianCorrelator& c, const CorrPfaffianHeader& h)
      : corr(c), header(h)
    {
      const auto pure = [](const auto& terms) {
        for (const auto& term : terms)
          for (const auto& [id, v] : term.word.vertices)
            if (v.first.type != 'M') return false;
        return true;
      };
      mesons = pure(corr.terms);
      for (const auto& e : corr.endpoints)
        if (!pure(e->factors)) mesons = false;
      if (mesons) collect();
    }

    std::size_t pairingCount() const { return pairings; }
    std::size_t collectedCount() const { return collected; }
    std::size_t productCount() const { return products.size(); }
    std::size_t traceCount() const { return traces.size(); }

    template<class Data>
    Complex evaluate(const Times& times, Data& data, PfaffianBaryonCache* cache = nullptr) const
    {
      if (mesons) return evaluateMesons(times, data);
      Complex sum{};
      forEachPfaffianTerm(corr, [&](const PfaffianTerm& term) {
        sum += evaluatePfaffianTerm(term, times, header, data, cache);
      });
      return sum;
    }
  };
}
