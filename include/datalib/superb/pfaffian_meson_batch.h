#pragma once

#include <datalib/superb/pfaffian_sum.h>
#include <numeric>
#include <tuple>

namespace Hadron
{
  // Experimental. Compile a pure-meson matrix with one common time binding.
  // Only the symbolic schedule persists between slices. All cancellations
  // remain local to one correlator and precede any cross-key sharing.
  class PfaffianMesonBatch
  {
    using Id = std::size_t;
    using List = std::vector<Id>;
    using Tensor = PfaffianBlocks::Tensor;
    using Complex = std::complex<double>;
    using Times = Datalib::Model::Array1dO<int>;
    static constexpr Id none = std::numeric_limits<Id>::max();

    struct Step
    {
      enum Kind { elementalLine, multiply, diagonal, close } kind;
      Id out, a, b; // elementalLine takes a node and destination point
    };
    struct Path
    {
      Id length, a, b; // length 1 takes node/point, others take child path IDs
    };
    using Ends = std::array<Id, 2>;

    std::vector<PfaffianSum::Node> nodes;
    std::vector<Step> program;
    std::vector<List> products;
    std::vector<std::vector<std::pair<Id, Complex>>> rows;
    Id peak = 0, originalPeak = 0, paths = 0, traces = 0, localTraces = 0, localProducts = 0;

    // Canonicalize again after translating local node IDs to a common
    // numbering. Point and momentum guide rotation, never vertex equality.
    std::vector<List> collect(const CorrPfaffianMap_t& map)
    {
      std::vector<List> cycles;
      std::map<List, Id> traceIds, productIds;
      std::vector<std::tuple<int, std::vector<int>, Id>> order;
      for (const auto& corr : map.corrs)
      {
        const PfaffianSum sum(corr, map.header);
        if (!sum.mesons)
          throw std::invalid_argument("Shared Pfaffian evaluation requires pure mesons");
        localTraces += sum.traces.size();
        localProducts += sum.products.size();
        List labels, ids;
        for (const auto& node : sum.nodes)
        {
          if (node.point < 1) throw std::invalid_argument("Invalid Pfaffian meson point");
          const Id id = std::find(nodes.begin(), nodes.end(), node) - nodes.begin();
          if (id == nodes.size())
          {
            order.emplace_back(node.point, std::vector<int>(node.vertex.mom), id);
            nodes.push_back(node);
          }
          labels.push_back(id);
        }
        for (const auto& trace : sum.traces)
        {
          List cycle;
          for (int j : trace) cycle.push_back(labels[j]);
          List best = cycle;
          for (Id j = 1; j < cycle.size(); ++j)
          {
            std::rotate(cycle.begin(), cycle.begin() + 1, cycle.end());
            if (std::lexicographical_compare(cycle.begin(), cycle.end(), best.begin(), best.end(),
                [&](Id a, Id b) { return order[a] < order[b]; })) best = cycle;
          }
          auto [it, fresh] = traceIds.try_emplace(best, cycles.size());
          if (fresh) cycles.push_back(std::move(best));
          ids.push_back(it->second);
        }
        auto& row = rows.emplace_back();
        for (const auto& [product, weight] : sum.products)
        {
          List key;
          for (int j : product) key.push_back(ids[j]);
          std::sort(key.begin(), key.end());
          auto [it, fresh] = productIds.try_emplace(key, products.size());
          if (fresh) products.push_back(std::move(key));
          row.emplace_back(it->second, weight);
        }
      }
      return cycles;
    }

    // A six-cycle joins two length-three paths. Traverse each connected
    // component of these joins before moving on. Short prefixes can span
    // components. Visiting a path's incidence list once keeps this linear.
    static List cluster(const std::vector<Path>& dag, const std::vector<Ends>& roots)
    {
      std::vector<List> users(dag.size());
      for (Id i = 0; i < roots.size(); ++i)
        for (Id p : roots[i])
          if (p != none && dag[p].length == 3) users[p].push_back(i);

      List order;
      std::vector<bool> seen(roots.size());
      for (Id i = 0; i < roots.size(); ++i)
      {
        if (seen[i]) continue;
        Id j = order.size();
        order.push_back(i);
        seen[i] = true;
        for (; j < order.size(); ++j)
          for (Id p : roots[order[j]])
          {
            if (p == none) continue;
            for (Id k : users[p])
              if (!seen[k])
              {
                seen[k] = true;
                order.push_back(k);
              }
            users[p].clear();
          }
      }
      return order;
    }

    void schedule(const std::vector<List>& cycles)
    {
      std::map<List, Id> pathIds;
      std::vector<Path> dag;
      std::vector<Ends> roots;
      // Include the destination point in the key. The destination vertex
      // enters the next path, while its time enters this path's last line.
      const auto intern = [&](auto&& self, const Id* first, Id length, Id end) -> Id {
        List key(first, first + length);
        key.push_back(end);
        if (auto it = pathIds.find(key); it != pathIds.end()) return it->second;
        Path op{length, *first, end};
        if (length > 1)
        {
          op.a = self(self, first, length - 1, nodes[first[length-1]].point);
          op.b = self(self, first + length - 1, 1, end);
        }
        const Id id = dag.size();
        dag.push_back(op);
        pathIds.emplace(std::move(key), id);
        return id;
      };
      for (const auto& cycle : cycles)
      {
        const Id m = cycle.size(), split = (m + 1) / 2;
        const Id a = intern(intern, cycle.data(), split, nodes[cycle[split % m]].point);
        const Id b = m == 1 ? none :
          intern(intern, cycle.data() + split, m - split, nodes[cycle.front()].point);
        roots.push_back({a, b});
      }
      paths = dag.size();
      traces = roots.size();
      List order(traces);
      std::iota(order.begin(), order.end(), Id(0));
      peak = originalPeak = linearize(dag, roots, order, program);
      std::vector<Step> alternate;
      const Id grouped = linearize(dag, roots, cluster(dag, roots), alternate);
      if (grouped < peak)
      {
        peak = grouped;
        program.swap(alternate);
      }
    }

    static Id linearize(const std::vector<Path>& dag, const std::vector<Ends>& roots,
                        const List& order, std::vector<Step>& steps)
    {
      // Count uses by distinct parent operations, including repeated inputs.
      // Assign reusable matrix buffers offline. The output needs a fresh
      // slot until both reads have completed, even at their last use.
      Id high = 0;
      List uses(dag.size()), slot(dag.size(), none), free;
      for (const auto& p : dag)
        if (p.length > 1) { ++uses[p.a]; ++uses[p.b]; }
      for (auto [a, b] : roots) { ++uses[a]; if (b != none) ++uses[b]; }
      const auto release = [&](Id p) {
        if (--uses[p] == 0) free.push_back(slot[p]);
      };
      const auto emit = [&](auto&& self, Id p) -> Id {
        if (slot[p] != none) return slot[p];
        auto [length, a, b] = dag[p];
        if (length > 1) { a = self(self, a); b = self(self, b); }
        if (free.empty()) slot[p] = high++;
        else { slot[p] = free.back(); free.pop_back(); }
        steps.push_back({length == 1 ? Step::elementalLine : Step::multiply, slot[p], a, b});
        if (length > 1) { release(dag[p].a); release(dag[p].b); }
        return slot[p];
      };
      for (Id i : order)
      {
        const auto [a, b] = roots[i];
        const Id left = emit(emit, a);
        const Id right = b == none ? none : emit(emit, b);
        steps.push_back({b == none ? Step::diagonal : Step::close, i, left, right});
        release(a);
        if (b != none) release(b);
      }
      if (free.size() != high || steps.size() != dag.size() + roots.size())
        throw std::logic_error("Incomplete Pfaffian meson schedule");
      return high;
    }

  public:
    explicit PfaffianMesonBatch(const CorrPfaffianMap_t& map) { schedule(collect(map)); }
    Id peakMatrices() const { return peak; }
    Id originalPeakMatrices() const { return originalPeak; }
    Id pathCount() const { return paths; }
    Id traceCount() const { return traces; }
    Id productCount() const { return products.size(); }
    Id perKeyTraces() const { return localTraces; }
    Id perKeyProducts() const { return localProducts; }

    template<class Data>
    std::vector<Complex> evaluate(const Times& times, Data& data, Id matrixBytes = 64u << 20) const
    {
      const int n = data.dimension();
      if (n < 1 || n > std::numeric_limits<int>::max() / n)
        throw std::invalid_argument("Invalid Pfaffian meson dimension");
      const Id volume = Id(n) * n;
      if (peak > matrixBytes / sizeof(Complex) / volume)
        throw std::length_error("Shared Pfaffian matrix budget exceeded. Use per-key evaluation.");
      for (const auto& node : nodes)
        if (node.point > times.size()) throw std::invalid_argument("Missing Pfaffian meson time");

      std::vector<Tensor> buffer(peak);
      std::vector<Complex> values(traces);
      for (const auto& [kind, out, a, b] : program)
      {
        if (kind == Step::elementalLine)
        {
          const auto& node = nodes[a];
          const int t = times[node.point];
          const auto& m = data.elemental(node.vertex, t);
          const auto& line = data.propagator(node.flavor, t, times[b]);
          if (m.size() != volume || line.size() != volume)
            throw std::invalid_argument("Invalid meson or perambulator shape");
          pfaffian_detail::multiply(m, line, buffer[out], n);
        }
        else if (kind == Step::multiply)
          pfaffian_detail::multiply(buffer[a], buffer[b], buffer[out], n);
        else if (kind == Step::diagonal)
          for (int i = 0; i < n; ++i) values[out] += buffer[a][i*n+i];
        else
          for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j)
              values[out] += buffer[a][i*n+j] * buffer[b][j*n+i];
      }
      std::vector<Complex> terms(products.size(), 1.);
      for (Id i = 0; i < products.size(); ++i)
        for (Id id : products[i]) terms[i] *= values[id];
      std::vector<Complex> result(rows.size());
      for (Id i = 0; i < rows.size(); ++i)
        for (const auto& [id, weight] : rows[i]) result[i] += weight * terms[id];
      return result;
    }
  };
}
