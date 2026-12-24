#pragma once

#include <datalib/superb/pfaffian_sum.h>
#include <set>
#include <span>

namespace Hadron
{
  // Normal order each v3 endpoint once. Completely local terms are
  // scalars. Terms with one open pair form a weighted matrix before the
  // join. Several open pairs retain their joint sparse coefficient.
  class PfaffianMesonEndpoints
  {
    friend class PfaffianMesonBatch;
    using Id = std::size_t;
    using List = std::vector<Id>;
    using Cycles = std::vector<List>;
    using Complex = std::complex<double>;
    using Coefficient = PfaffianSum::Coefficient;
    using Node = PfaffianSum::Node;
    using Tensor = PfaffianBlocks::Tensor;
    using Ends = std::pair<char, char>; // original incoming bar and outgoing q
    using Flavors = std::vector<Ends>;
    using Chains = std::vector<std::pair<Ends, List>>;

    struct Contribution
    {
      Complex weight;
      List path;
      Cycles loops;
      bool operator==(const Contribution&) const = default;
    };
    using Formula = std::vector<Contribution>;
    struct State
    {
      Cycles paths; // one per free pair, in the same order as the signature
      Cycles loops;
      Complex weight;
    };
    using Boundary = std::map<Flavors, std::vector<State>>;
    using LocalSum = std::map<std::pair<Chains, Cycles>, Coefficient>;

    struct Stats
    {
      Id points = 0, factors = 0, scalarSums = 0, matrixSums = 0;
      Id partials = 0, joins = 0, residuals = 0;
    } stats;

    const CorrPfaffianHeader& header;
    bool zeroLoops;
    std::vector<Node> nodes;
    std::vector<Formula> formulas; // empty for an ordinary operator
    std::map<const PfaffianEndpoint*, std::pair<Boundary,Id>> boundaries;
    std::map<List, Id> traceIds, productIds;
    Cycles traces, products;
    std::vector<std::vector<std::pair<Id, Complex>>> rows;
    Id localTraces = 0, localProducts = 0;

    Id physical(const Node& node)
    {
      for (Id i = 0; i < nodes.size(); ++i)
        if (formulas[i].empty() && node == nodes[i]) return i;
      nodes.push_back(node);
      formulas.emplace_back();
      return nodes.size()-1;
    }

    // Preserve orientation and multiplicity. Rotation alone is immaterial.
    List canonical(List cycle) const
    {
      List best = cycle;
      const auto less = [&](Id a, Id b) {
        if (nodes[a].point != nodes[b].point) return nodes[a].point < nodes[b].point;
        const auto& x = nodes[a].vertex.mom;
        const auto& y = nodes[b].vertex.mom;
        if (x.size() != y.size()) return x.size() < y.size();
        for (int d = 0; d < x.size(); ++d)
          if (x[d] != y[d]) return x[d] < y[d];
        return a < b;
      };
      for (Id i = 1; i < cycle.size(); ++i)
      {
        std::rotate(cycle.begin(), cycle.begin()+1, cycle.end());
        if (std::lexicographical_compare(cycle.begin(), cycle.end(), best.begin(), best.end(), less))
          best = cycle;
      }
      return best;
    }

    void expand(const PfaffianFactor& factor, int point, LocalSum& terms)
    {
      const auto& w = factor.word;
      const int n = int(w.vertices.size());
      if (n < 1 || n > 3 || w.prod.size() != 2*n)
        throw std::invalid_argument("Endpoint evaluation requires one to three mesons per point");
      List ids;
      std::vector<int> slots;
      Flavors flavors;
      int sign = 1;
      for (const auto& [id, v] : w.vertices)
      {
        if (v.first.type != 'M' || v.second != point || (!v.first.smearedP && n != 1))
          throw std::invalid_argument("Expected meson endpoints with any current at its own point");
        const auto axes = pfaffian_detail::fieldSlots(w, id, 2);
        const auto& bar = w.prod[axes[0]];
        const auto& q = w.prod[axes[1]];
        if (!bar.conj || q.conj) throw std::invalid_argument("Expected meson slots [bar,q]");
        for (int slot : axes)
        {
          for (int previous : slots) if (previous > slot) sign = -sign;
          slots.push_back(slot);
        }
        flavors.emplace_back(bar.flavor, q.flavor);
        ids.push_back(physical({v.first, point, pfaffian_detail::lineFlavor(q.flavor, header)}));
      }

      // Partial injection q -> bar at this point. Unassigned rows and
      // columns have to connect to another point later. In [bar,q] order
      // each closed cycle contributes -1, independent of its length.
      std::array<int, 3> next{-1,-1,-1};
      const auto choose = [&](auto&& self, int i, unsigned used) -> void {
        if (i < n)
        {
          next[i] = -1;
          self(self, i+1, used);
          for (int j = 0; j < n; ++j)
            if (!(used & (1u << j)) && flavors[i].second == flavors[j].first)
            {
              if (zeroLoops && !nodes[ids[i]].vertex.smearedP) continue;
              next[i] = j;
              self(self, i+1, used | (1u << j));
            }
          return;
        }
        ++stats.partials;
        Chains paths;
        Cycles loops;
        unsigned seen = 0;
        for (int start = 0; start < n; ++start)
          if (!(used & (1u << start)))
          {
            List path;
            int j = start;
            for (;;)
            {
              seen |= 1u << j;
              path.push_back(ids[j]);
              if (next[j] < 0) break;
              j = next[j];
            }
            paths.push_back({{flavors[start].first, flavors[j].second}, std::move(path)});
          }
        for (int start = 0; start < n; ++start)
          if (!(seen & (1u << start)))
          {
            List cycle;
            int j = start;
            do
            {
              cycle.push_back(ids[j]);
              seen |= 1u << j;
              j = next[j];
            } while (j != start);
            loops.push_back(canonical(std::move(cycle)));
          }
        std::sort(paths.begin(), paths.end());
        std::sort(loops.begin(), loops.end());
        const int parity = loops.size() % 2 ? -sign : sign;
        terms[{std::move(paths), std::move(loops)}] += double(parity) * factor.weight;
      };
      choose(choose, 0, 0);
    }

    void prepare(const PfaffianEndpoint& ep, Boundary& result)
    {
      ++stats.points;
      stats.factors += ep.factors.size();
      LocalSum terms;
      for (const auto& f : ep.factors) expand(f, ep.point, terms);
      std::map<Flavors, Formula> sums;
      for (const auto& [entry, coeff] : terms)
      {
        const auto weight = coeff.value();
        if (weight == Complex{}) continue;
        const auto& [chains, loops] = entry;
        Flavors signature;
        Cycles paths;
        for (const auto& [ends, path] : chains)
        {
          signature.push_back(ends);
          paths.push_back(path);
        }
        // A current stands for a whole generalized propagator, never
        // an open distillation matrix. Retain each current and its weight.
        if (chains.size() > 1 || (!paths.empty() && !nodes[paths.front().front()].vertex.smearedP))
          result[signature].push_back({std::move(paths), loops, weight});
        else
          sums[signature].push_back({weight, paths.empty() ? List{} : paths.front(), loops});
      }

      const Id first = nodes.size();
      for (auto& [signature, sum] : sums)
      {
        const bool scalar = signature.empty();
        auto& states = result[signature];
        if (!scalar && sum.size() == 1 && sum.front().loops.empty() && sum.front().path.size() == 1)
        {
          states.push_back({{sum.front().path}, {}, sum.front().weight});
          continue;
        }
        const Id representative = scalar ? sum.front().loops.front().front() : sum.front().path.back();
        const auto flavor = nodes[representative].flavor;
        Id id = first;
        while (id < nodes.size() && !(nodes[id].flavor == flavor && formulas[id] == sum)) ++id;
        if (id == nodes.size())
        {
          nodes.push_back(nodes[representative]);
          formulas.push_back(std::move(sum));
          if (scalar) ++stats.scalarSums;
          else ++stats.matrixSums;
        }
        if (scalar) states.push_back({{}, {{id}}, 1.});
        else states.push_back({{{id}}, {}, 1.});
      }
    }

    // Match the still-open ends by original flavor and point. Reuse each
    // compatible permutation for the whole group of spatial operators.
    void join(const std::vector<const Boundary*>& ends, std::map<List,Coefficient>& row)
    {
      Flavors flavors;
      List point;
      std::vector<const std::vector<State>*> groups;
      const auto select = [&](auto&& self, Id p) -> void {
        if (p < ends.size())
        {
          for (const auto& [signature, states] : *ends[p])
          {
            const Id before = flavors.size();
            if (before + signature.size() > 6)
              throw std::invalid_argument("Endpoint evaluation supports up to six mesons");
            flavors.insert(flavors.end(), signature.begin(), signature.end());
            point.resize(flavors.size(), p);
            groups.push_back(&states);
            self(self, p+1);
            groups.pop_back();
            point.resize(before);
            flavors.resize(before);
          }
          return;
        }
        const Id n = flavors.size();
        std::array<Id,6> next{};
        const auto connect = [&](auto&& recur, Id i, unsigned used) -> void {
          if (i < n)
          {
            for (Id j = 0; j < n; ++j)
              if (point[i] != point[j] && !(used & (1u << j)) && flavors[i].second == flavors[j].first)
              {
                next[i] = j;
                recur(recur, i+1, used | (1u << j));
              }
            return;
          }
          Cycles wiring;
          while (used)
          {
            const Id start = std::countr_zero(used);
            Id j = start;
            auto& cycle = wiring.emplace_back();
            do
            {
              cycle.push_back(j);
              used ^= 1u << j;
              j = next[j];
            } while (j != start);
          }
          std::array<const List*,6> paths{};
          List product;
          const auto trace = [&](const List& cycle) {
            const auto [it,fresh] = traceIds.try_emplace(cycle, traces.size());
            if (fresh) traces.push_back(cycle);
            product.push_back(it->second);
          };
          const auto emit = [&](auto&& apply, Id k, Id offset, Complex weight) -> void {
            if (k < groups.size())
            {
              for (const auto& state : *groups[k])
              {
                const Id before = product.size();
                for (const auto& loop : state.loops) trace(loop);
                Id index = offset;
                for (const auto& path : state.paths) paths[index++] = &path;
                apply(apply, k+1, index, weight * state.weight);
                product.resize(before);
              }
              return;
            }
            ++stats.joins;
            if (n > ends.size()) ++stats.residuals;
            for (const auto& wire : wiring)
            {
              List cycle;
              for (Id j : wire) cycle.insert(cycle.end(), paths[j]->begin(), paths[j]->end());
              trace(canonical(std::move(cycle)));
            }
            auto key = product;
            std::sort(key.begin(), key.end());
            row[std::move(key)] += weight;
          };
          emit(emit, 0, 0, wiring.size() % 2 ? -1. : 1.);
        };
        connect(connect, 0, 0);
      };
      select(select, 0);
    }

    PfaffianMesonEndpoints(std::span<const PfaffianCorrelator> corrs,
                           const CorrPfaffianHeader& h, bool zero)
      : header(h), zeroLoops(zero)
    {
      if (h.version != CorrPfaffianEndpointVersion)
        throw std::invalid_argument("Factored evaluation requires a v3 Pfaffian map");
      std::map<Id,Id> compact;
      Cycles kept;
      for (const auto& corr : corrs)
      {
        if (corr.endpoints.size() < 2 || corr.endpoints.size() > 3)
          throw std::invalid_argument("Expected two or three endpoints");
        std::vector<const Boundary*> ends;
        Id maxOrder = 0;
        for (const auto& ep : corr.endpoints)
        {
          if (!ep || ep->point != int(ends.size()+1) || ep->factors.empty())
            throw std::invalid_argument("Invalid Pfaffian endpoint");
          auto [it, fresh] = boundaries.try_emplace(ep.get());
          auto& [boundary, largest] = it->second;
          if (fresh)
          {
            for (const auto& f : ep->factors) largest = std::max(largest, f.word.vertices.size());
            prepare(*ep, boundary);
          }
          maxOrder += largest;
          ends.push_back(&boundary);
        }
        if (maxOrder > 6) throw std::invalid_argument("Expected up to six mesons");
        std::map<List,Coefficient> coefficients;
        join(ends, coefficients);
        std::set<Id> used;
        auto& row = rows.emplace_back();
        for (const auto& [key,coeff] : coefficients)
          if (const auto weight = coeff.value(); weight != Complex{})
          {
            ++localProducts;
            List product;
            for (Id id : key)
            {
              auto [it,fresh] = compact.try_emplace(id, kept.size());
              if (fresh) kept.push_back(std::move(traces[id]));
              product.push_back(it->second);
              used.insert(id);
            }
            const auto [it,fresh] = productIds.try_emplace(product,products.size());
            if (fresh) products.push_back(std::move(product));
            row.emplace_back(it->second, weight);
          }
        localTraces += used.size();
      }
      traces = std::move(kept);
    }

    // Scratch is scoped to one numerical window. A projected matrix is
    // replaced when its endpoint time changes, never multiplied by the
    // number of samples. Local operator paths contain no unsmeared fields.
    template<class Data>
    struct Workspace
    {
      const std::vector<Node>& nodes;
      const std::vector<Formula>& formulas;
      Data& data;
      int n;
      Id volume;
      Tensor path, tmp;
      std::map<Id, std::pair<int,Tensor>> matrices;

      Workspace(const std::vector<Node>& v, const std::vector<Formula>& f, Data& d)
        : nodes(v), formulas(f), data(d), n(d.dimension()), volume(Id(n)*n) {}

      void check(const Tensor& x) const
      {
        if (x.size() != volume) throw std::invalid_argument("Invalid endpoint matrix dimension");
      }

      // M_1 P_11 M_2 ... P_11 M_k, with both external axes left open.
      const Tensor& chain(const List& ids, int t)
      {
        path = data.elemental(nodes[ids.front()].vertex, t);
        check(path);
        for (Id i = 1; i < ids.size(); ++i)
        {
          const auto& p = data.propagator(nodes[ids[i-1]].flavor, t, t);
          const auto& m = data.elemental(nodes[ids[i]].vertex, t);
          check(p);
          check(m);
          pfaffian_detail::multiply(path, p, tmp, n);
          pfaffian_detail::multiply(tmp, m, path, n);
        }
        return path;
      }

      Complex loop(const List& ids, int t)
      {
        const auto& node = nodes[ids.back()];
        if (!node.vertex.smearedP)
        {
          if constexpr (requires { data.currentLoop(node.vertex, node.flavor, t); })
            return data.currentLoop(node.vertex, node.flavor, t);
          else throw std::invalid_argument("Missing disconnected current provider");
        }
        const auto& m = chain(ids, t);
        const auto& p = data.propagator(node.flavor, t, t);
        check(p);
        Complex z{};
        for (int i = 0; i < n; ++i)
          for (int j = 0; j < n; ++j) z += m[i*n+j] * p[j*n+i];
        return z;
      }

      Complex coefficient(const Contribution& term, int t)
      {
        Complex z = term.weight;
        for (const auto& ids : term.loops) z *= loop(ids, t);
        return z;
      }

      Complex scalar(Id id, int t)
      {
        Coefficient sum;
        for (const auto& term : formulas[id]) sum += coefficient(term, t);
        return sum.value();
      }

      const Tensor& matrix(Id id, int t)
      {
        auto& [time, result] = matrices[id];
        if (time == t && !result.empty()) return result;
        result.assign(volume, {});
        for (const auto& term : formulas[id])
        {
          const auto weight = coefficient(term, t);
          const auto& m = chain(term.path, t);
          for (Id i = 0; i < volume; ++i) result[i] += weight * m[i];
        }
        time = t;
        return result;
      }
    };
  };
}
