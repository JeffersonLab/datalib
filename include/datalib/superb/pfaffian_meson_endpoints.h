#pragma once

#include <datalib/superb/pfaffian_sum.h>
#include <datalib/superb/pfaffian_spin_demand.h>
#include <set>
#include <span>
#include <tuple>

namespace Hadron
{
  // Normal order each v3 endpoint once. Completely local terms are
  // scalars. Terms with one open pair form a weighted matrix before the
  // join. Several open pairs retain their joint sparse coefficient.
  class PfaffianMesonEndpoints
  {
    friend class PfaffianMesonBatch;
    using Id = std::size_t;
    static constexpr Id maxMesons = PfaffianSum::maxMesons;
    static constexpr int maxAtPoint = 4;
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
      Id subsets = 0, covers = 0, candidates = 0, flavorMatches = 0;
      Id pairSums = 0, pairPaths = 0;
      Id exteriorTensors = 0, exteriorTerms = 0, exteriorEntries = 0;
      Id exteriorPairs = 0, exteriorProducts = 0;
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
      if (n < 1 || n > maxAtPoint || w.prod.size() != 2*n)
        throw std::invalid_argument("Endpoint evaluation requires one to four mesons per point");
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
      std::array<int, maxAtPoint> next{};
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
            if (before + signature.size() > maxMesons)
              throw std::invalid_argument("Endpoint evaluation supports up to eight mesons");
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
        std::array<Id,maxMesons> next{};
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
          std::array<const List*,maxMesons> paths{};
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

    // Group identical physical chains across flavor assignments. The
    // signature is permuted WITH the paths and the coefficient belongs
    // to the entire tuple. Equal paths keep separate numbered slots.
    using FlavorTable = std::map<Flavors, Coefficient>;
    using Bundles = std::map<std::pair<Cycles, Cycles>, FlavorTable>;
    std::map<const Boundary*, Bundles> bundles;

    // With three mesons and two exposed chains the only nontrivial
    // path has length two. Hold its spectator fixed. Fold paths into
    // one matrix only when their ENTIRE flavor tables agree up to sign.
    // Even a singleton can expose a reusable M_a P_tt M_b at fixed t.
    using SignedPaths = std::vector<std::pair<List, int>>;
    std::map<SignedPaths, Id> projected;

    void projectPairs(Bundles& grouped)
    {
      using Weights = std::vector<std::tuple<Flavors, double, double>>;
      std::map<std::pair<List, Weights>, SignedPaths> sums;
      for (auto it = grouped.begin(); it != grouped.end(); )
      {
        const auto& [paths, local] = it->first;
        // Four mesons also allow (2,2) and (1,2) with a local loop.
        // Keep their joint weights in the ordinary recurrence.
        if (paths.size() != 2 || paths.back().size() != 2 ||
            !local.empty() || paths.front().size() != 1)
        {
          ++it;
          continue;
        }
        Weights table;
        int sign = 1;
        for (const auto& [labels, coeff] : it->second)
        {
          const auto w = coeff.value();
          if (w == Complex{}) continue;
          if (table.empty() && (w.real() < 0 || (w.real() == 0 && w.imag() < 0))) sign = -1;
          table.emplace_back(labels, sign*w.real(), sign*w.imag());
        }
        if (!table.empty()) sums[{paths.front(), std::move(table)}].emplace_back(paths.back(), sign);
        it = grouped.erase(it);
      }
      for (auto& [key, sum] : sums)
      {
        const auto& [spectator, table] = key;
        const int sign = sum.front().second;
        for (auto& term : sum) term.second *= sign;
        auto [it, fresh] = projected.try_emplace(sum, nodes.size());
        if (fresh)
        {
          const Id last = sum.front().first.back();
          nodes.push_back(nodes[last]);
          auto& formula = formulas.emplace_back();
          for (const auto& [path, phase] : sum)
            formula.push_back({double(phase), path, {}});
          stats.pairPaths += sum.size();
          ++stats.pairSums;
          ++stats.matrixSums;
        }
        auto& result = grouped[{{spectator, {it->second}}, {}}];
        for (const auto& [labels, re, im] : table)
          result[labels] += Complex(sign*re, sign*im);
      }
    }

    const Bundles& group(const Boundary* boundary)
    {
      auto [pos, fresh] = bundles.try_emplace(boundary);
      if (!fresh) return pos->second;
      for (const auto& [signature, states] : *boundary)
        for (const auto& state : states)
        {
          std::vector<std::pair<List, Ends>> ordered;
          for (Id i = 0; i < signature.size(); ++i)
            ordered.emplace_back(state.paths[i], signature[i]);
          std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
            if (a.first.size() != b.first.size()) return a.first.size() < b.first.size();
            return a < b;
          });
          Cycles paths;
          Flavors labels;
          for (const auto& [path, ends] : ordered)
          {
            paths.push_back(path);
            labels.push_back(ends);
          }
          pos->second[{paths, state.loops}][labels] += state.weight;
        }
      projectPairs(pos->second);
      return pos->second;
    }

    // C(S) = -sum_{c through min(S)} c * C(S minus c), C({}) = 1.
    // A cycle is oriented, and two adjacent slots must be at different
    // endpoints. Memoize the residual covers for each endpoint layout.
    // The original flavor constraints are imposed on the complete wiring.
    struct Cover
    {
      Cycles cycles;
      std::array<Id, maxMesons> next{};
      int sign = 1;
    };
    using Covers = std::vector<Cover>;
    std::map<List, Covers> layouts;

    const Covers& covers(const List& point)
    {
      auto [pos, fresh] = layouts.try_emplace(point);
      if (!fresh) return pos->second;
      const unsigned all = (1u << point.size()) - 1;
      std::vector<Covers> cache(all+1);
      std::vector<bool> ready(all+1);
      cache[0].emplace_back();
      ready[0] = true;
      const auto solve = [&](auto&& self, unsigned mask) -> const Covers& {
        if (ready[mask]) return cache[mask];
        ready[mask] = true;
        ++stats.subsets;
        const Id first = std::countr_zero(mask);
        List cycle{first};
        const auto walk = [&](auto&& extend, unsigned left) -> void {
          const Id last = cycle.back();
          if (point[last] != point[first])
            for (const auto& tail : self(self, left))
            {
              auto& cover = cache[mask].emplace_back(tail);
              cover.sign = -cover.sign;
              cover.cycles.push_back(cycle);
              for (Id i = 0; i < cycle.size(); ++i)
                cover.next[cycle[i]] = cycle[(i+1) % cycle.size()];
            }
          for (unsigned bits = left; bits; bits &= bits-1)
          {
            const Id j = std::countr_zero(bits);
            if (point[last] == point[j]) continue;
            cycle.push_back(j);
            extend(extend, left ^ (1u << j));
            cycle.pop_back();
          }
        };
        walk(walk, mask ^ (1u << first));
        return cache[mask];
      };
      solve(solve, all);
      pos->second = std::move(cache[all]);
      stats.covers += pos->second.size();
      return pos->second;
    }

    // Once all but the last endpoint are labeled, the wiring determines
    // every bar and quark on that endpoint. Look up its JOINT weight.
    // No Cartesian expansion over its labels is needed.
    Complex contractFlavors(const Cover& cover, const std::vector<const FlavorTable*>& tables,
                            Id count)
    {
      const Id split = count - tables.back()->begin()->first.size();
      std::array<Ends, maxMesons> labels;
      Flavors required(count - split);
      Coefficient sum;
      const auto assign = [&](auto&& self, Id p, Id offset, Complex weight) -> void {
        if (p+1 < tables.size())
        {
          for (const auto& [f, w] : *tables[p])
          {
            std::copy(f.begin(), f.end(), labels.begin() + offset);
            self(self, p+1, offset + f.size(), weight * w.value());
          }
          return;
        }
        for (Id i = 0; i < count; ++i)
        {
          const Id j = cover.next[i];
          if (i >= split) required[i-split].second = labels[j].first;
          else if (j >= split) required[j-split].first = labels[i].second;
          else if (labels[i].second != labels[j].first) return;
        }
        const auto it = tables.back()->find(required);
        if (it == tables.back()->end()) return;
        ++stats.flavorMatches;
        sum += weight * it->second.value();
      };
      assign(assign, 0, 0, double(cover.sign));
      return sum.value();
    }

    // Antisymmetrize both sets of k open source indices. Keep k matrix
    // IDs and a permutation instead of a tensor of rank 2k in spin-mode space.
    using ExteriorKey = std::pair<List,List>;
    struct Exterior
    {
      Id tuples = 0;
      std::map<ExteriorKey, FlavorTable> entries;
    };
    std::map<std::pair<const Boundary*,Id>, Exterior> exterior;

    const Exterior& sourceTensor(const Boundary* source, Id k)
    {
      auto [it, fresh] = exterior.try_emplace(std::pair{source,k});
      auto& tensor = it->second;
      if (!fresh) return tensor;
      // sigma sends sink q to source bar, tau sends source q to sink bar.
      // The full permutation exchanges two sets of k slots, giving (-1)^k.
      std::vector<std::pair<List,int>> permutations;
      List order(k);
      for (Id i = 0; i < k; ++i) order[i] = i;
      do
      {
        int sign = 1;
        for (Id i = 0; i < k; ++i)
          for (Id j = 0; j < i; ++j)
            if (order[j] > order[i]) sign = -sign;
        permutations.emplace_back(order,sign);
      } while (std::next_permutation(order.begin(),order.end()));
      for (const auto& [shape, weights] : group(source))
      {
        const auto& [open, local] = shape;
        if (open.size() != k) continue;
        ++tensor.tuples;
        for (const auto& [sigma,sgnS] : permutations)
          for (const auto& [tau,sgnT] : permutations)
          {
            const double sign = (k%2 ? -1. : 1.) * sgnS * sgnT;
            List word(k), pi(k);
            for (Id i = 0; i < k; ++i)
            {
              word[i] = open[sigma[i]].front();
              pi[i] = tau[sigma[i]];
            }
            auto& table = tensor.entries[{word, pi}];
            Flavors exposed(k);
            for (const auto& [labels, coeff] : weights)
            {
              for (Id i = 0; i < k; ++i)
              {
                exposed[i].second = labels[sigma[i]].first;
                exposed[tau[i]].first = labels[i].second;
              }
              table[exposed] += sign * coeff.value();
              ++stats.exteriorTerms;
            }
          }
      }
      if (tensor.tuples) ++stats.exteriorTensors;
      for (auto& [key, table] : tensor.entries)
      {
        std::erase_if(table, [](const auto& x) { return x.second.value() == Complex{}; });
        stats.exteriorEntries += table.size();
      }
      return tensor;
    }

    void contractExterior(const Cycles& sink, const FlavorTable& weights,
                          const Exterior& tensor, std::map<List,Coefficient>& row)
    {
      stats.exteriorPairs += tensor.tuples;
      for (const auto& [key, table] : tensor.entries)
      {
        ++stats.candidates;
        Coefficient sum;
        for (const auto& [labels, coeff] : table)
          if (auto it = weights.find(labels); it != weights.end())
          {
            ++stats.flavorMatches;
            sum += it->second.value() * coeff.value();
          }
        const auto weight = sum.value();
        if (weight == Complex{}) continue;
        ++stats.exteriorProducts;
        ++stats.joins;
        ++stats.residuals;
        // Following pi closes the open source chains through the
        // sink. The antisymmetrizer has already supplied all cycle signs.
        const auto& [word, pi] = key;
        List product;
        unsigned left = (1u << sink.size()) - 1;
        while (left)
        {
          const Id start = std::countr_zero(left);
          Id i = start;
          List cycle;
          do
          {
            left ^= 1u << i;
            cycle.push_back(sink[i].front());
            cycle.push_back(word[i]);
            i = pi[i];
          } while (i != start);
          auto canonicalCycle = canonical(std::move(cycle));
          const auto [it, fresh] = traceIds.try_emplace(canonicalCycle, traces.size());
          if (fresh) traces.push_back(std::move(canonicalCycle));
          product.push_back(it->second);
        }
        std::sort(product.begin(), product.end());
        row[std::move(product)] += weight;
      }
    }

    void recur(const std::vector<const Boundary*>& ends, std::map<List,Coefficient>& row,
               Id exteriorOrder)
    {
      List point;
      std::vector<const List*> paths, loops;
      std::vector<const FlavorTable*> tables;
      const auto select = [&](auto&& self, Id p) -> void {
        if (p < ends.size())
        {
          for (const auto& [shape, weights] : group(ends[p]))
          {
            const Id before = paths.size(), closed = loops.size();
            const auto& [open, local] = shape;
            // Only at maximum order must all chains be singletons.
            // Three exposed chains after one local pairing in a four-meson
            // endpoint must keep the local factors and use covers().
            if (exteriorOrder && p == 0 && open.size() == exteriorOrder)
            {
              contractExterior(open, weights, sourceTensor(ends.back(),exteriorOrder), row);
              continue;
            }
            if (ends.size() == 2 && p == 1 && before != open.size()) continue;
            for (const auto& path : open) paths.push_back(&path);
            for (const auto& loop : local) loops.push_back(&loop);
            point.resize(paths.size(), p);
            tables.push_back(&weights);
            self(self, p+1);
            tables.pop_back();
            point.resize(before);
            paths.resize(before);
            loops.resize(closed);
          }
          return;
        }
        for (const auto& cover : covers(point))
        {
          ++stats.candidates;
          const auto weight = contractFlavors(cover, tables, paths.size());
          if (weight == Complex{}) continue;
          ++stats.joins;
          if (paths.size() > ends.size()) ++stats.residuals;
          List key;
          const auto trace = [&](const List& cycle) {
            const auto [it,fresh] = traceIds.try_emplace(cycle, traces.size());
            if (fresh) traces.push_back(cycle);
            key.push_back(it->second);
          };
          for (const auto* loop : loops) trace(*loop);
          for (const auto& wire : cover.cycles)
          {
            List cycle;
            for (Id j : wire) cycle.insert(cycle.end(), paths[j]->begin(), paths[j]->end());
            trace(canonical(std::move(cycle)));
          }
          std::sort(key.begin(), key.end());
          row[std::move(key)] += weight;
        }
      };
      select(select, 0);
    }

    PfaffianMesonEndpoints(std::span<const PfaffianCorrelator> corrs,
                           const CorrPfaffianHeader& h, bool zero, bool recurrence,
                           bool antisymmetric = false)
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
        Id maxOrder = 0, largestPoint = 0;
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
          largestPoint = std::max(largestPoint,largest);
          ends.push_back(&boundary);
        }
        if (maxOrder > maxMesons)
          throw std::invalid_argument("Expected up to eight mesons");
        const Id exteriorOrder = antisymmetric && ends.size() == 2 && largestPoint >= 3
                               ? largestPoint : 0;
        std::map<List,Coefficient> coefficients;
        if (recurrence || antisymmetric) recur(ends, coefficients, exteriorOrder);
        else join(ends, coefficients);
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

    // Only ordinary nodes occur inside a matrix formula. Node identity
    // includes the physical outgoing line flavor, also for mixed masses.
    struct Projection
    {
      List outputs;
      bool fourth = false;
      std::map<Id,Id> prefixes;

      void add(Id id, const Formula& formula)
      {
        outputs.push_back(id);
        for (const auto& term : formula)
        {
          if (term.path.size() == 4) fourth = true;
          for (Id i = 1; i < term.path.size(); ++i)
            prefixes.try_emplace(term.path[i-1], prefixes.size());
          for (const auto& cycle : term.loops)
            if (cycle.size() == 2)
              for (Id j : cycle) prefixes.try_emplace(j, prefixes.size());
        }
      }
    };

    // Mirror the prefix and suffix sharing in Workspace::project.
    // Every use in every projected sum feeds the same logical product.
    struct ProjectionSpin
    {
      using Demand = pfaffian_detail::SpinDemand;
      Demand* graph = nullptr;
      Demand::Counts* counts = nullptr;
      std::map<Id,Id> prefixes;
      std::map<std::pair<Id,Id>,Id> pairs;
      std::map<std::array<Id,3>,Id> triples;
      std::map<std::array<Id,4>,Id> quads;

      void multiply(Id id, const Tensor& a, const Tensor& b, Tensor& out, int n, Id& spins) const
      {
        if (graph->multiply(id,a,b,out,n,*counts)) ++spins;
      }
    };

    // Tr(A B) without conjugation. Traverse short strips of B so its
    // columns can share cache lines without a transposed matrix.
    static Complex traceProduct(const Tensor& a, const Tensor& b, int n)
    {
      double re = 0, im = 0;
      constexpr int strip = 16;
      for (int k = 0; k < n; k += strip)
        for (int i = 0; i < n; ++i)
          for (int j = k; j < std::min(k + strip, n); ++j)
          {
            const auto x = a[i*n+j], y = b[j*n+i];
            re += x.real()*y.real() - x.imag()*y.imag();
            im += x.real()*y.imag() + x.imag()*y.real();
          }
      return {re, im};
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
      Tensor path, tmp, fourth;
      std::map<Id, std::pair<int,Tensor>> matrices;
      std::vector<Tensor> pool, source;
      std::vector<Tensor*> projected;
      std::map<Id,Complex> sourceScalars;
      pfaffian_detail::SpinDemand::Counts* localCounts = nullptr;
      Id* localSpins = nullptr;

      Workspace(const std::vector<Node>& v, const std::vector<Formula>& f, Data& d)
        : nodes(v), formulas(f), data(d), n(d.dimension()), volume(Id(n)*n) {}

      const Tensor& check(const Tensor& x) const
      {
        if (x.size() != volume) throw std::invalid_argument("Invalid endpoint matrix dimension");
        return x;
      }

      // M_1 P_11 M_2 ... P_11 M_k, with both external axes left open.
      const Tensor& chain(const List& ids, int t, bool closing = false)
      {
        path = data.elemental(nodes[ids.front()].vertex, t);
        check(path);
        // A closed scalar loop is a separate consumer. It has no matrix
        // dependencies outside this chain, so solve it on demand, including
        // the support of the last propagator in the trace.
        pfaffian_detail::SpinDemand local;
        List operations;
        if (localCounts && closing && ids.size() > 1)
        {
          Id current = local.input(path,n);
          for (Id i = 1; i < ids.size(); ++i)
          {
            const Id p = local.input(data.propagator(nodes[ids[i-1]].flavor,t,t), n);
            const Id m = local.input(data.elemental(nodes[ids[i]].vertex,t), n);
            operations.push_back(current = local.product(current,p));
            operations.push_back(current = local.product(current,m));
          }
          local.trace(current, local.input(data.propagator(nodes[ids.back()].flavor,t,t), n));
          local.propagate();
        }
        for (Id i = 1; i < ids.size(); ++i)
        {
          const auto& p = data.propagator(nodes[ids[i-1]].flavor, t, t);
          const auto& m = data.elemental(nodes[ids[i]].vertex, t);
          check(p);
          check(m);
          if (operations.empty())
          {
            pfaffian_detail::multiply(path, p, tmp, n);
            pfaffian_detail::multiply(tmp, m, path, n);
          }
          else
          {
            if (local.multiply(operations[2*i-2], path, p, tmp, n, *localCounts)) ++*localSpins;
            if (local.multiply(operations[2*i-1], tmp, m, path, n, *localCounts)) ++*localSpins;
          }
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
        const auto& m = chain(ids, t, true);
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

      // All projections at one point and one time. Keep U_i = M_i P(t,t)
      // in the idle path pool. Build V_kl = U_k M_l, then U_j V_kl,
      // then U_i (U_j V_kl) as needed. Scatter each suffix to all
      // its consumers before overwriting its buffer.
      Id project(const Projection& plan, int t, std::span<Tensor> outputs, Id* spins = nullptr,
                 const ProjectionSpin* pruning = nullptr)
      {
        const auto multiplyBare = [&](const Tensor& a, const Tensor& b, Tensor& out, bool left) {
          if (spins && pfaffian_detail::spinMultiply(a, b, out, n, left)) ++*spins;
          else pfaffian_detail::multiply(a, b, out, n);
        };
        const auto elemental = [&](Id id) -> decltype(auto) {
          return data.elemental(nodes[id].vertex, t);
        };
        for (auto [id, slot] : plan.prefixes)
        {
          const auto& p = data.propagator(nodes[id].flavor, t, t);
          check(p);
          if (pruning)
            pruning->multiply(pruning->prefixes.at(id), check(elemental(id)), p, pool[slot], n, *spins);
          else multiplyBare(check(elemental(id)), p, pool[slot], true);
        }
        Id products = plan.prefixes.size();
        const auto u = [&](Id id) -> const Tensor& { return pool[plan.prefixes.at(id)]; };
        const auto add = [&](Id id, Complex weight, const Tensor& m) {
          auto& result = *projected[id];
          for (Id i = 0; i < volume; ++i) result[i] += weight * m[i];
        };
        using Weights = std::vector<std::pair<Id,Complex>>;
        // Each suffix is live only until its last longer prefix consumes it.
        // nodes.size() marks a contribution with no additional left factor.
        using Uses = std::map<Id,Weights>;
        std::map<std::pair<Id,Id>,std::map<Id,Uses>> suffixes;
        std::map<List,Complex> closed;
        for (Id i = 0; i < plan.outputs.size(); ++i)
        {
          const Id id = plan.outputs[i];
          projected[id] = &outputs[i];
          outputs[i].assign(volume, {});
          for (const auto& term : formulas[id])
          {
            Complex weight = term.weight;
            for (const auto& cycle : term.loops)
            {
              auto [it, fresh] = closed.try_emplace(cycle);
              if (fresh)
                it->second = cycle.size() == 2 ? traceProduct(u(cycle[0]), u(cycle[1]), n)
                                               : loop(cycle, t);
              weight *= it->second;
            }
            const auto& ids = term.path;
            const Id k = ids.size();
            if (k == 1) add(id, weight, check(elemental(ids.front())));
            else
            {
              const Id middle = k >= 3 ? ids[k-3] : nodes.size();
              const Id first = k == 4 ? ids[0] : nodes.size();
              suffixes[{ids[k-2],ids[k-1]}][middle][first].emplace_back(id,weight);
            }
          }
        }
        for (const auto& [pair, uses] : suffixes)
        {
          if (pruning)
            pruning->multiply(pruning->pairs.at(pair), u(pair.first), check(elemental(pair.second)), path, n, *spins);
          else multiplyBare(u(pair.first), check(elemental(pair.second)), path, false);
          ++products;
          for (const auto& [middle, prefixes] : uses)
          {
            if (middle != nodes.size())
            {
              if (pruning)
                pruning->multiply(pruning->triples.at({middle,pair.first,pair.second}), u(middle), path, tmp, n, *spins);
              else pfaffian_detail::multiply(u(middle), path, tmp, n);
              ++products;
            }
            for (const auto& [first, weights] : prefixes)
            {
              if (first != nodes.size())
              {
                if (pruning)
                  pruning->multiply(pruning->quads.at({first,middle,pair.first,pair.second}),
                                    u(first), tmp, fourth, n, *spins);
                else pfaffian_detail::multiply(u(first), tmp, fourth, n);
                ++products;
              }
              const auto& result = first != nodes.size() ? fourth : middle != nodes.size() ? tmp : path;
              for (auto [id, weight] : weights) add(id,weight,result);
            }
          }
        }
        return products;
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
