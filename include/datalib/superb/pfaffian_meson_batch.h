#pragma once

#include <datalib/superb/pfaffian_meson_endpoints.h>
#include <numeric>
#include <span>
#include <tuple>

namespace Hadron
{
  // Experimental. Compile a pure-meson matrix with one common time binding.
  // A window can share translated one-point traces. All cancellations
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
      enum Kind { elementalLine, multiply, diagonal, close, currentLoop, closeCurrent } kind;
      Id out, a, b; // elementalLine takes a node and destination point
    };
    struct Path
    {
      Id length, a, b; // length 1 takes node/point, others take child path IDs
    };
    using Ends = std::array<Id, 2>;

    using Endpoints = PfaffianMesonEndpoints;
    template<class Data> using Workspace = Endpoints::Workspace<Data>;
    std::vector<Endpoints::Formula> formulas;
    Endpoints::Stats stats;
    std::vector<PfaffianSum::Node> nodes;
    // Each path step is a smeared node followed by an ordinary line,
    // or by a generalized propagator through the indicated current.
    std::vector<Ends> lines;
    // A trace with a single varying current is cut after J. The path
    // from the next meson up to the last one is common to every sample.
    struct Cut { Id first, last, current; };
    std::vector<Cut> cuts;
    std::vector<Step> program;
    std::vector<Step> localProgram;
    List localPoint, localIndex;
    std::vector<bool> translate;
    int averageExtent;
    bool streaming = false;
    Endpoints::Projection source, sink;
    Id localTracesInBatch = 0;
    std::vector<List> products;
    std::vector<std::vector<std::pair<Id, Complex>>> rows;
    Id peak = 0, originalPeak = 0, paths = 0, traces = 0, localTraces = 0, localProducts = 0;

    // Canonicalize again after translating local node IDs to a common
    // numbering. Point and momentum guide rotation, never vertex equality.
    std::vector<List> collect(std::span<const PfaffianCorrelator> corrs,
                              const CorrPfaffianHeader& header, bool zeroLoops)
    {
      std::vector<List> cycles;
      std::map<List, Id> traceIds, productIds;
      std::vector<std::tuple<int, std::vector<int>, Id>> order;
      for (const auto& corr : corrs)
      {
        const PfaffianSum sum(corr, header);
        if (!sum.mesons)
          throw std::invalid_argument("Shared Pfaffian evaluation requires pure mesons");
        // Drop a zeroed loop's entire product before requesting any of its
        // other factors. A connected current is never dropped by this option.
        const auto omitted = [&](const auto& product) {
          return zeroLoops && std::any_of(product.begin(), product.end(), [&](int id) {
            const auto& trace = sum.traces[id];
            return trace.size() == 1 && !sum.nodes[trace.front()].vertex.smearedP;
          });
        };
        std::vector<bool> needed(sum.traces.size());
        for (const auto& term : sum.products)
          if (!omitted(term.first))
            for (int id : term.first) needed[id] = true;
        List labels, ids(sum.traces.size(), none);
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
        for (Id i = 0; i < sum.traces.size(); ++i)
        {
          if (!needed[i]) continue;
          ++localTraces;
          const auto& trace = sum.traces[i];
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
          ids[i] = it->second;
        }
        auto& row = rows.emplace_back();
        for (const auto& [product, weight] : sum.products)
        {
          if (omitted(product)) continue;
          ++localProducts;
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

    // A six-cycle joins length-three paths. A four-cycle after current
    // fusion joins length-two paths. Traverse each connected
    // component of these joins before moving on. Short prefixes can span
    // components. Visiting a path's incidence list once keeps this linear.
    static List cluster(const std::vector<Path>& dag, const std::vector<Ends>& roots, Id length)
    {
      std::vector<List> users(dag.size());
      for (Id i = 0; i < roots.size(); ++i)
        for (Id p : roots[i])
          if (p != none && dag[p].length == length) users[p].push_back(i);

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

    void schedule(const std::vector<List>& cycles, const List& selected, std::vector<Step>& steps, bool cut, bool recurrence)
    {
      std::map<Ends, Id> lineIds;
      std::map<List, Id> pathIds;
      std::vector<Path> dag;
      std::vector<Ends> roots;
      List cutIds(selected.size(), none);
      const auto point = [&](Id line) { return nodes[lines[line][0]].point; };
      // Include the destination point in the key. The destination vertex
      // enters the next path, while its time enters this path's last line.
      const auto intern = [&](auto&& self, const Id* first, Id length, Id end) -> Id {
        List key(first, first + length);
        key.push_back(end);
        if (auto it = pathIds.find(key); it != pathIds.end()) return it->second;
        Path op{length, *first, end};
        // In each alternating triple build the sink-to-source pair first.
        // Thus A(BC) and (AB)C can reuse the same two-step matrices.
        if (stats.exteriorTensors && length == 3 && point(first[0]) == 2 &&
            point(first[1]) == 1 && point(first[2]) == 2 && end == 1)
        {
          op.a = self(self, first, 1, point(first[1]));
          op.b = self(self, first+1, 2, end);
        }
        else if (length > 1)
        {
          op.a = self(self, first, length - 1, point(first[length-1]));
          op.b = self(self, first + length - 1, 1, end);
        }
        const Id id = dag.size();
        dag.push_back(op);
        pathIds.emplace(std::move(key), id);
        return id;
      };
      for (Id index : selected)
      {
        const auto& trace = cycles[index];
        if (trace.size() == 1 && (!nodes[trace.front()].vertex.smearedP ||
            (!formulas.empty() && !formulas[trace.front()].empty() &&
             formulas[trace.front()].front().path.empty())))
        {
          roots.push_back({none, none});
          continue;
        }
        if (cut)
        {
          auto insertion = std::find_if(trace.begin(), trace.end(),
                                        [&](Id i) { return !nodes[i].vertex.smearedP; });
          if (insertion != trace.end())
          {
            List path(insertion + 1, trace.end());
            path.insert(path.end(), trace.begin(), insertion);
            const Id last = path.back();
            if (nodes[last].flavor != nodes[*insertion].flavor)
              throw std::invalid_argument("Generalized propagator requires equal line flavors");
            cutIds[roots.size()] = cuts.size();
            cuts.push_back({path.front(), last, *insertion});
            path.pop_back();
            for (Id& id : path)
            {
              const Ends line{id, none};
              auto [it, fresh] = lineIds.try_emplace(line, lines.size());
              if (fresh) lines.push_back(line);
              id = it->second;
            }
            const Id prefix = path.empty() ? none :
                intern(intern, path.data(), path.size(), nodes[last].point);
            roots.push_back({prefix, none});
            continue;
          }
        }
        // Fuse only after collecting the signed products. In particular,
        // shortening the trace must never change the permutation parity.
        List cycle;
        for (Id j = 0; j < trace.size(); ++j)
        {
          const Id a = trace[j], b = trace[(j+1) % trace.size()];
          if (!nodes[a].vertex.smearedP)
          {
            if (!nodes[b].vertex.smearedP)
              throw std::invalid_argument("Adjacent unsmeared currents require a higher propagator");
            continue;
          }
          const Id current = nodes[b].vertex.smearedP ? none : b;
          if (current != none && nodes[a].flavor != nodes[b].flavor)
            throw std::invalid_argument("Generalized propagator requires equal line flavors");
          const Ends line{a, current};
          auto [it, fresh] = lineIds.try_emplace(line, lines.size());
          if (fresh) lines.push_back(line);
          cycle.push_back(it->second);
        }
        // Keep two projected operators in opposite halves of a four-cycle.
        // This avoids constructing a distinct projected-projected product
        // for each pair of spectator choices.
        if (recurrence && cycle.size() == 4)
        {
          const auto composite = [&](Id i) { return !formulas[lines[cycle[i]][0]].empty(); };
          if ((composite(0) && composite(1)) || (composite(2) && composite(3)))
            std::rotate(cycle.begin(), cycle.begin()+1, cycle.end());
          // Plain four-cycles build the opposite orientation. This lets
          // the six-cycle stage release its two-step matrices earlier.
          else if (stats.exteriorTensors && !composite(0) && !composite(1) &&
                   !composite(2) && !composite(3))
            std::rotate(cycle.begin(), cycle.begin()+1, cycle.end());
        }
        const Id m = cycle.size(), split = (m + 1) / 2;
        const Id a = intern(intern, cycle.data(), split, point(cycle[split % m]));
        const Id b = m == 1 ? none :
          intern(intern, cycle.data() + split, m - split, point(cycle.front()));
        roots.push_back({a, b});
      }
      paths += dag.size();
      List order(roots.size());
      std::iota(order.begin(), order.end(), Id(0));
      const Id original = linearize(dag, roots, order, steps);
      Id best = original;
      for (Id length : {3, 2})
      {
        if (std::none_of(dag.begin(), dag.end(), [=](const Path& p) { return p.length == length; }))
          continue;
        std::vector<Step> alternate;
        const Id grouped = linearize(dag, roots, cluster(dag, roots, length), alternate);
        if (grouped < best)
        {
          best = grouped;
          steps.swap(alternate);
        }
      }
      if (recurrence && !cut)
      {
        // Process long paths together, then shorter ones. Within each
        // length, close a connected component before opening another.
        List grouped;
        for (Id n : {3, 2, 1, 0})
        {
          auto subset = roots;
          const auto length = [&](Id i) { return roots[i][0] == none ? 0 : dag[roots[i][0]].length; };
          for (Id i = 0; i < roots.size(); ++i)
            if (length(i) != n) subset[i] = {none, none};
          for (Id i : cluster(dag, subset, n))
            if (length(i) == n) grouped.push_back(i);
        }
        std::vector<Step> alternate;
        const Id high = linearize(dag, roots, grouped, alternate);
        if (high < best)
        {
          best = high;
          steps.swap(alternate);
        }
        if (streaming && !roots.empty())
        {
          // The long paths can peak before any projected pair is read.
          // Also try consuming short components first. Score both orders
          // including the sink sums still awaiting their final read.
          std::reverse(grouped.begin(), grouped.end());
          alternate.clear();
          const Id reverse = linearize(dag, roots, grouped, alternate);
          auto chosen = planStream(steps, best);
          auto other = planStream(alternate, reverse);
          if (other.slots < chosen.slots)
          {
            steps.swap(alternate);
            chosen = std::move(other);
          }
          best = chosen.slots;
          source = std::move(chosen.source);
          sink = std::move(chosen.sink);
        }
      }
      if (cut)
      {
        // A fixed current trace can have a long shared prefix that is
        // never itself a trace root. Group its indirect users too.
        auto prefixes = roots;
        for (auto& ends : prefixes)
          for (auto& id : ends)
            while (id != none && dag[id].length > 2) id = dag[id].a;
        std::vector<Step> alternate;
        const Id grouped = linearize(dag, roots, cluster(dag, prefixes, 2), alternate);
        if (grouped < best)
        {
          best = grouped;
          steps.swap(alternate);
        }
      }
      for (auto& step : steps)
      {
        if (step.kind != Step::diagonal && step.kind != Step::currentLoop) continue;
        if (cutIds[step.out] != none)
        {
          step.kind = Step::closeCurrent;
          step.b = cutIds[step.out];
        }
        else if (step.kind == Step::currentLoop) step.a = cycles[selected[step.out]].front();
      }
      originalPeak = std::max(originalPeak, original);
      peak = std::max(peak, best);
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
      for (auto [a, b] : roots)
      {
        if (a != none) ++uses[a];
        if (b != none) ++uses[b];
      }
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
        if (a == none)
        {
          steps.push_back({Step::currentLoop, i, none, none});
          continue;
        }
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

    // linearize assigns slots in ascending order on their first write.
    // A sink projection read for the last time when h slots have been
    // opened can start in any slot >= h. Place the last reads at the
    // high end, allowing later path products to overwrite spent sums.
    struct StreamPlan
    {
      Id slots;
      Endpoints::Projection source, sink;
    };

    StreamPlan planStream(const std::vector<Step>& steps, Id slots) const
    {
      StreamPlan plan{slots, {}, {}};
      Id high = 0;
      std::map<Id,Id> last;
      for (const auto& step : steps)
      {
        if (step.kind == Step::multiply || step.kind == Step::elementalLine)
          high = std::max(high, step.out + 1);
        if (step.kind != Step::elementalLine) continue;
        const Id id = lines[step.a][0];
        if (!formulas[id].empty()) last[id] = high;
      }
      std::vector<Ends> reads;
      for (const auto& [id, h] : last)
        if (nodes[id].point == 2) plan.source.add(id, formulas[id]);
        else reads.push_back({h, id});
      std::sort(reads.begin(), reads.end());
      for (const auto& [h, id] : reads)
      {
        plan.slots = std::max(plan.slots, h + reads.size() - plan.sink.outputs.size());
        plan.sink.add(id, formulas[id]);
      }
      plan.slots = std::max({plan.slots, plan.source.prefixes.size(),
                             plan.sink.prefixes.size() + reads.size()});
      return plan;
    }

  public:
    enum class Strategy { shared, endpoints, recurrence, antisymmetric, streaming };

    struct StreamStats
    {
      Id sourceBuilds = 0, sourceReuses = 0, sinkBuilds = 0;
      Id sourceProducts = 0, sinkProducts = 0;
    };

    explicit PfaffianMesonBatch(const CorrPfaffianMap_t& map, bool zeroUnsmeared = false,
                                 int average = 0, bool factorEndpoints = false)
      : PfaffianMesonBatch(map.corrs, map.header, zeroUnsmeared, average, factorEndpoints) {}

    PfaffianMesonBatch(std::span<const PfaffianCorrelator> corrs, const CorrPfaffianHeader& header,
                       bool zeroUnsmeared, int average, bool factorEndpoints = false)
      : PfaffianMesonBatch(corrs, header, zeroUnsmeared, average,
                          factorEndpoints ? Strategy::endpoints : Strategy::shared) {}

    PfaffianMesonBatch(std::span<const PfaffianCorrelator> corrs, const CorrPfaffianHeader& header,
                       bool zeroUnsmeared, int average, Strategy strategy) : averageExtent(average)
    {
      if (average < 0) throw std::invalid_argument("Invalid averaging extent");
      std::vector<List> cycles;
      const bool factorEndpoints = strategy != Strategy::shared;
      streaming = strategy == Strategy::streaming;
      if (streaming && (average || std::any_of(corrs.begin(), corrs.end(),
                          [](const auto& c) { return c.endpoints.size() != 2; })))
        throw std::invalid_argument("Streaming requires unaveraged two-point mesons");
      const bool exterior = strategy == Strategy::antisymmetric || streaming;
      const bool recurrent = strategy == Strategy::recurrence || exterior;
      if (factorEndpoints)
      {
        Endpoints plan(corrs, header, zeroUnsmeared, recurrent, exterior);
        nodes = std::move(plan.nodes);
        formulas = std::move(plan.formulas);
        products = std::move(plan.products);
        rows = std::move(plan.rows);
        cycles = std::move(plan.traces);
        localProducts = plan.localProducts;
        localTraces = plan.localTraces;
        stats = plan.stats;
        if (streaming && std::any_of(nodes.begin(), nodes.end(),
                                    [](const auto& node) { return !node.vertex.smearedP; }))
          throw std::invalid_argument("Streaming requires smeared mesons");
      }
      else cycles = collect(corrs, header, zeroUnsmeared);
      // Cutting an alternating six-cycle into two length-three arcs gives
      // three choices up to swapping halves. Weight each arc by its cost
      // divided by the number of closures that could reuse it.
      if (stats.exteriorTensors)
      {
        using Arc = std::array<Id, 3>;
        const auto arc = [](const List& c, Id i) {
          return Arc{c[i], c[(i+1)%6], c[(i+2)%6]};
        };
        std::map<Arc, Id> frequency;
        std::vector<List*> alternating;
        for (auto& c : cycles)
        {
          if (c.size() != 6) continue;
          Id i = 0;
          while (i < 6 && nodes[c[i]].point == int(1+i%2)) ++i;
          if (i < 6) continue;
          alternating.push_back(&c);
          for (i = 0; i < 6; ++i) ++frequency[arc(c,i)];
        }
        for (auto* p : alternating)
        {
          auto& c = *p;
          double best = std::numeric_limits<double>::infinity();
          Id offset = 0;
          for (Id i = 0; i < 3; ++i)
          {
            const double cost = 1. / frequency.at(arc(c,i)) + 1. / frequency.at(arc(c,i+3));
            if (cost < best) { best = cost; offset = i; }
          }
          std::rotate(c.begin(), c.begin() + offset, c.end());
        }
      }
      traces = cycles.size();
      // Only tabulate traces used by a fully translatable product. Other
      // one-point factors may have data at the requested times only.
      std::vector<bool> needed(traces);
      localPoint.resize(traces);
      translate.resize(products.size());
      if (averageExtent)
      {
        for (Id i = 0; i < traces; ++i)
        {
          const auto& cycle = cycles[i];
          const int point = nodes[cycle.front()].point;
          if (std::all_of(cycle.begin(), cycle.end(), [&](Id j) { return nodes[j].point == point; }))
            localPoint[i] = point;
        }
        for (Id i = 0; i < products.size(); ++i)
        {
          const auto& ids = products[i];
          if (std::all_of(ids.begin(), ids.end(), [&](Id id) { return localPoint[id] != 0; }))
          {
            translate[i] = true;
            for (Id id : ids) needed[id] = true;
          }
        }
      }
      List local, dynamic;
      for (Id i = 0; i < traces; ++i)
      {
        if (!needed[i]) localPoint[i] = 0;
        auto& ids = needed[i] ? local : dynamic;
        localIndex.push_back(ids.size());
        ids.push_back(i);
      }
      if (local.empty()) averageExtent = 0;
      // Isolated current loops and products with translated one-point
      // pieces use the general schedule. Cut only one connected current.
      const bool cut = factorEndpoints && local.empty() && !corrs.empty() &&
        corrs.front().endpoints.size() == 3 &&
        std::all_of(nodes.begin(), nodes.end(), [](const auto& node) {
          return (node.point == 2) == !node.vertex.smearedP;
        }) && std::all_of(cycles.begin(), cycles.end(), [&](const auto& cycle) {
          return std::count_if(cycle.begin(), cycle.end(), [&](Id i) { return nodes[i].point == 2; })
                 <= (cycle.size() > 1 ? 1 : 0);
        });
      schedule(cycles, dynamic, program, cut, recurrent);
      schedule(cycles, local, localProgram, false, recurrent);
      localTracesInBatch = local.size();
    }
    const auto& endpointStats() const { return stats; }
    Id endpointMatrixBound() const
    {
      // Local path construction uses two work matrices. Closing a cut
      // against G can reuse one of them after the last matrix is ready.
      if (!traces) return 0;
      if (streaming) return source.outputs.size() + (stats.matrixSums || stats.scalarSums ? 2 : 0);
      if (stats.scalarSums || stats.matrixSums) return stats.matrixSums + 2;
      return cuts.empty() ? 0 : 1;
    }
    Id peakMatrices() const { return peak; }
    Id originalPeakMatrices() const { return originalPeak; }
    Id currentTraceCount() const { return cuts.size(); }
    Id pathCount() const { return paths; }
    Id tabulatedTraceCount() const { return localTracesInBatch; }
    Id translatedProductCount() const { return std::count(translate.begin(), translate.end(), true); }
    Id traceCount() const { return traces; }
    Id productCount() const { return products.size(); }
    Id perKeyTraces() const { return localTraces; }
    Id perKeyProducts() const { return localProducts; }

    // Only products composed entirely of one-point traces are translated.
    // Each trace in such a product uses the SAME source shift. Keep the
    // table local to this configuration and reuse it across sample times.
    template<class Data>
    std::vector<std::vector<Complex>> evaluateWindow(const std::vector<Times>& window, Data& data,
                                                     Id matrixBytes = 64u << 20,
                                                     StreamStats* counts = nullptr) const
    {
      Workspace<Data> workspace(nodes, formulas, data);
      StreamStats stats;
      std::vector<std::vector<Complex>> result, table;
      for (const auto& times : window)
      {
        if (streaming && (times.size() != 2 || times[2] != window.front()[2]))
          throw std::invalid_argument("Streaming requires a fixed source at point two");
        for (const auto& node : nodes)
          if (node.point > times.size() || times[node.point] < 0 ||
              (averageExtent && times[node.point] >= averageExtent))
            throw std::invalid_argument("Invalid Pfaffian meson time");
      }
      std::vector<std::vector<Complex>> block;
      Id first = 0;
      for (Id dt = 0; dt < window.size(); ++dt)
      {
        const auto& times = window[dt];
        if (averageExtent && table.empty())
          for (int t = 0; t < averageExtent; ++t)
          {
            Times same = times;
            for (int i = 1; i <= same.size(); ++i) same[i] = t;
            auto slice = execute(localProgram, localTracesInBatch, {&same,1}, data, workspace, matrixBytes, stats);
            table.push_back(std::move(slice.front()));
          }
        if (dt == first + block.size())
        {
          first = dt;
          Id end = dt+1;
          if (!cuts.empty())
            while (end < window.size() && window[end][1] == times[1] && window[end][3] == times[3])
              ++end;
          block = execute(program, traces - localTracesInBatch, {window.data()+dt, end-dt},
                          data, workspace, matrixBytes, stats);
          if (streaming)
          {
            if constexpr (requires { data.finishMesonSample(times[2]); })
              data.finishMesonSample(times[2]);
          }
        }
        const auto& dynamic = block[dt-first];
        std::vector<Complex> terms(products.size());
        for (Id i = 0; i < products.size(); ++i)
        {
          const int count = averageExtent && translate[i] ? averageExtent : 1;
          for (int shift = 0; shift < count; ++shift)
          {
            Complex value = 1.;
            for (Id id : products[i])
            {
              const Id p = localPoint[id], j = localIndex[id];
              if (!p) value *= dynamic[j];
              else value *= table[(Id(times[p]) + shift) % averageExtent][j];
            }
            terms[i] += value;
          }
          terms[i] /= double(count);
        }
        auto& sums = result.emplace_back(rows.size());
        for (Id i = 0; i < rows.size(); ++i)
          for (const auto& [id, weight] : rows[i]) sums[i] += weight * terms[id];
      }
      if (counts) *counts = stats;
      return result;
    }

    template<class Data>
    std::vector<Complex> evaluate(const Times& times, Data& data, Id matrixBytes = 64u << 20) const
    {
      auto result = evaluateWindow({times}, data, matrixBytes);
      return std::move(result.front());
    }

  private:
    template<class Data>
    std::vector<std::vector<Complex>> execute(const std::vector<Step>& steps, Id count,
                                std::span<const Times> bindings, Data& data,
                                Workspace<Data>& workspace, Id matrixBytes, StreamStats& counts) const
    {
      const auto& times = bindings.front();
      const int n = data.dimension();
      if (n < 1 || n > std::numeric_limits<int>::max() / n)
        throw std::invalid_argument("Invalid Pfaffian meson dimension");
      const Id volume = Id(n) * n;
      if (peak + endpointMatrixBound() > matrixBytes / sizeof(Complex) / volume)
        throw std::length_error("Pfaffian matrix budget exceeded for this meson schedule");
      std::vector<std::vector<Complex>> block(bindings.size(), std::vector<Complex>(count));
      if (!count) return block;
      std::vector<Tensor> localBuffer;
      auto& buffer = streaming ? workspace.pool : localBuffer;
      buffer.resize(peak);
      if (streaming)
      {
        if (workspace.projected.empty())
        {
          workspace.projected.resize(nodes.size());
          workspace.source.resize(source.outputs.size());
          counts.sourceProducts = workspace.project(source, times[2], workspace.source);
          counts.sourceBuilds = source.outputs.size();
        }
        else counts.sourceReuses += source.outputs.size();
        counts.sinkProducts += workspace.project(sink, times[1],
                                    std::span<Tensor>(buffer).last(sink.outputs.size()));
        counts.sinkBuilds += sink.outputs.size();
      }
      auto& values = block.front();
      const auto elemental = [&](Id id, auto apply) {
        const auto& node = nodes[id];
        const int t = times[node.point];
        if (streaming && workspace.projected[id]) apply(*workspace.projected[id]);
        else if (!formulas.empty() && !formulas[id].empty()) apply(workspace.matrix(id, t));
        else apply(data.elemental(node.vertex, t));
      };
      for (const auto& [kind, out, a, b] : steps)
      {
        if (kind == Step::elementalLine)
        {
          const auto [first, current] = lines[a];
          const auto& node = nodes[first];
          const int t = times[node.point];
          const auto multiplyLine = [&](const Tensor& line) {
            const auto apply = [&](const Tensor& m) {
              if (m.size() != volume || line.size() != volume)
                throw std::invalid_argument("Invalid meson or perambulator shape");
              pfaffian_detail::multiply(m, line, buffer[out], n);
            };
            elemental(first, apply);
          };
          if (current == none)
            multiplyLine(data.propagator(node.flavor, t, times[b]));
          else
          {
            const auto& j = nodes[current];
            if constexpr (requires { data.generalized(j.vertex, node.flavor, t, t, t); })
              multiplyLine(data.generalized(j.vertex, node.flavor, t, times[j.point], times[b]));
            else throw std::invalid_argument("Missing generalized propagator provider");
          }
        }
        else if (kind == Step::closeCurrent)
        {
          const auto [first,last,current] = cuts[b];
          const auto& j = nodes[current];
          const char f = nodes[last].flavor;
          if constexpr (requires { data.generalized(j.vertex, f, 0, 0, 0); })
          {
            const int left = times[nodes[last].point], right = times[nodes[first].point];
            // Close Tr(X M_last G) against every insertion time while
            // this prefix is live. Retain only the resulting scalars.
            elemental(last, [&](const Tensor& lastMatrix) {
              workspace.check(lastMatrix);
              if (a != none) pfaffian_detail::multiply(buffer[a], lastMatrix, workspace.tmp, n);
              const Tensor& fixed = a == none ? lastMatrix : workspace.tmp;
              for (Id dt = 0; dt < bindings.size(); ++dt)
              {
                const auto& g = data.generalized(j.vertex, f, left, bindings[dt][j.point], right);
                workspace.check(g);
                Complex z{};
                for (int i = 0; i < n; ++i)
                  for (int k = 0; k < n; ++k) z += fixed[i*n+k] * g[k*n+i];
                block[dt][out] = z;
              }
            });
          }
          else throw std::invalid_argument("Missing generalized propagator provider");
        }
        else if (kind == Step::currentLoop)
        {
          const auto& j = nodes[a];
          if (streaming && j.point == 2)
          {
            auto [it, fresh] = workspace.sourceScalars.try_emplace(a);
            if (fresh) it->second = workspace.scalar(a, times[2]);
            values[out] = it->second;
          }
          else if (!formulas.empty() && !formulas[a].empty())
            values[out] = workspace.scalar(a, times[j.point]);
          else if constexpr (requires { data.currentLoop(j.vertex, j.flavor, times[j.point]); })
            values[out] = data.currentLoop(j.vertex, j.flavor, times[j.point]);
          else throw std::invalid_argument("Missing disconnected current provider");
        }
        else if (kind == Step::multiply)
          pfaffian_detail::multiply(buffer[a], buffer[b], buffer[out], n);
        else if (kind == Step::diagonal)
          for (int i = 0; i < n; ++i) values[out] += buffer[a][i*n+i];
        else if (streaming)
          values[out] = Endpoints::traceProduct(buffer[a], buffer[b], n);
        else
          for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j)
              values[out] += buffer[a][i*n+j] * buffer[b][j*n+i];
      }
      if (block.size() > 1)
        for (const auto& step : steps)
          if (step.kind == Step::diagonal || step.kind == Step::close || step.kind == Step::currentLoop)
            for (Id dt = 1; dt < block.size(); ++dt) block[dt][step.out] = values[step.out];
      return block;
    }
  };
}
