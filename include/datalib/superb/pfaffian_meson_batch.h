#pragma once

#include <datalib/superb/pfaffian_meson_endpoints.h>
#include <datalib/superb/pfaffian_four_cycle.h>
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

    using Weights = pfaffian_detail::FourCycleWeights;
    using Phase = Weights::Phase;
    struct Step
    {
      enum Kind { elementalLine, multiply, combine, diagonal, close, currentLoop, closeCurrent } kind;
      Id out, a, b; // elementalLine takes a node and destination point
      Phase phase{}; // combine adds phase times the second argument
    };
    struct Path
    {
      Id length, a, b; // length 1 takes node/point, others take child path IDs
      Phase phase{}; // length 0 is an elementwise linear combination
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
    bool streaming = false, spinBlocks = false, backward = false;
    struct Bridge { Id node = none; bool build = false; };
    std::vector<Bridge> bridges;
    bool bridgeScratch = false;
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

    // Eight-cycles join paths of length four. A four-cycle after current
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
      for (Id length : {4, 3, 2})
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
        for (Id n : {4, 3, 2, 1, 0})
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
        if (p.length != 1) { ++uses[p.a]; ++uses[p.b]; }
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
        auto [length, a, b, phase] = dag[p];
        if (length != 1) { a = self(self, a); b = self(self, b); }
        if (free.empty()) slot[p] = high++;
        else { slot[p] = free.back(); free.pop_back(); }
        const auto kind = !length ? Step::combine : length == 1 ? Step::elementalLine : Step::multiply;
        steps.push_back({kind, slot[p], a, b, phase});
        if (length != 1) { release(dag[p].a); release(dag[p].b); }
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
      if (free.size() != high || steps.size() != dag.size() + order.size())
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
        if (step.kind == Step::multiply || step.kind == Step::combine || step.kind == Step::elementalLine)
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

    // Score rotations by reuse of both halves. For eight-cycles,
    // step by two to keep all pairs sink-first in both length-four paths.
    template<Id Half, Id Stride = 1>
    static void cutCycles(const std::vector<List*>& cycles, bool refine)
    {
      if (cycles.empty()) return;
      using Arc = std::array<Id,Half>;
      const auto arc = [](const List& c, Id i) {
        Arc path;
        for (Id j = 0; j < Half; ++j) path[j] = c[(i+j) % (2*Half)];
        return path;
      };
      std::map<Arc,Id> frequency;
      for (const auto* c : cycles)
        for (Id i = 0; i < 2*Half; i += Stride) ++frequency[arc(*c,i)];
      const auto cost = [&](const List& c, Id i) {
        return 1. / frequency.at(arc(c,i)) + 1. / frequency.at(arc(c,i+Half));
      };
      if (refine)
      {
        // Candidates that lose every local comparison should not
        // inflate the reuse estimate. Preserve ties and a unit prior.
        auto votes = frequency;
        for (auto& [key, count] : votes) count = 1;
        for (const auto* c : cycles)
        {
          auto best = cost(*c,0);
          for (Id i = Stride; i < Half; i += Stride) best = std::min(best,cost(*c,i));
          for (Id i = 0; i < Half; i += Stride)
            if (cost(*c,i) == best)
            {
              ++votes[arc(*c,i)];
              ++votes[arc(*c,i+Half)];
            }
        }
        frequency.swap(votes);
      }
      List offsets(cycles.size());
      for (Id j = 0; j < cycles.size(); ++j)
      {
        const auto& c = *cycles[j];
        for (Id i = Stride; i < Half; i += Stride)
          if (cost(c,i) < cost(c,offsets[j])) offsets[j] = i;
      }
      if (refine)
      {
        // Remove each choice from the reference counts, then minimize
        // the actual number of new paths, using popularity for ties.
        std::map<Arc,Id> used;
        for (Id j = 0; j < cycles.size(); ++j)
          for (Id k : {Id(0),Half}) ++used[arc(*cycles[j],offsets[j]+k)];
        for (int pass = 0; pass < 8; ++pass)
        {
          const Id before = used.size();
          for (Id j = 0; j < cycles.size(); ++j)
          {
            const Id index = pass%2 ? cycles.size()-1-j : j;
            const auto& c = *cycles[index];
            auto& offset = offsets[index];
            for (Id k : {Id(0),Half})
            {
              auto it = used.find(arc(c,offset+k));
              if (--it->second == 0) used.erase(it);
            }
            const auto count = [&](Id i) {
              auto it = used.find(arc(c,i));
              return it == used.end() ? Id(0) : it->second;
            };
            const auto score = [&](Id i) {
              const Id a = count(i), b = count(i+Half);
              return std::pair{(a == 0) + (b == 0), 1./(1+a) + 1./(1+b)};
            };
            offset = 0;
            for (Id i = Stride; i < Half; i += Stride)
              if (score(i) < score(offset)) offset = i;
            for (Id k : {Id(0),Half}) ++used[arc(c,offset+k)];
          }
          if (used.size() == before) break;
        }
      }
      for (Id i = 0; i < cycles.size(); ++i)
      {
        auto& c = *cycles[i];
        std::rotate(c.begin(), c.begin()+offsets[i], c.end());
      }
    }

    // The plain four- and six-cycles use sink-first pairs. Group the
    // six-cycles by common triples, then close each four-cycle as soon
    // as both of its pairs are available.
    static std::pair<List,std::map<Id,Id>> plainOrder(const std::vector<Path>& dag,
                         const std::vector<Ends>& roots, const List& fours, const List& sixes)
    {
      std::vector<Ends> links;
      for (Id i : sixes) links.push_back(roots[i]);
      List order = cluster(dag, links, 3);
      std::reverse(order.begin(), order.end());
      List first(dag.size());
      for (Id j = 0; j < order.size(); ++j)
        for (Id t : links[order[j]])
          for (Id p : {dag[t].a, dag[t].b})
            if (dag[p].length == 2 && !first[p]) first[p] = j+1;
      std::vector<List> pending(order.size()+1);
      for (Id i : fours)
        pending[std::max(first[roots[i][0]],first[roots[i][1]])].push_back(i);
      List plain;
      for (Id j = 0; j <= order.size(); ++j)
      {
        if (j) plain.push_back(sixes[order[j-1]]);
        plain.insert(plain.end(), pending[j].begin(), pending[j].end());
      }
      // Index pairs by their first use in this part of the schedule.
      std::map<Id,Id> rank;
      for (Id i : plain)
        for (Id t : roots[i])
        {
          Id p = t;
          if (dag[t].length == 3) p = dag[dag[t].a].length == 2 ? dag[t].a : dag[t].b;
          rank.try_emplace(p,rank.size());
        }
      return {std::move(plain), std::move(rank)};
    }

  public:
    struct CrossStats
    {
      Id originalPaths = 0, originalPeak = 0, kept = 0, rebuilt = 0;
    };

    struct FourStats
    {
      Id originalPaths = 0, blocks = 0, reduced = 0, savedTraces = 0, combinations = 0;
    };

  private:
    CrossStats cross;
    FourStats four;

    // For consecutive bare pairs (M_i P)(M_j Q), hoist P(M_j Q)
    // when at least two left mesons can use it. One dense product and
    // k spin permutations cost (1+k/4) full products. Projection has
    // finished, so its path buffer is free until another local loop.
    void planBridges()
    {
      if (paths >= cross.originalPaths) return;
      // Without local projections the shared product needs its own slot.
      // Require room for that slot within the original streaming bound.
      if (!stats.matrixSums && !stats.scalarSums && peak >= cross.originalPeak) return;
      bridges.resize(program.size());
      List bare(peak, none);
      Id start = none, right = none, first = none;
      for (Id k = 0; k < program.size(); ++k)
      {
        const auto& s = program[k];
        if (s.kind == Step::elementalLine)
        {
          const auto [id,current] = lines[s.a];
          bare[s.out] = current == none && formulas[id].empty() ? id : none;
        }
        else if (s.kind == Step::multiply)
        {
          const Id i = bare[s.a], j = bare[s.b];
          bare[s.out] = none;
          if (i == none || j == none) continue;
          if (start == none || j != right || nodes[i].point != nodes[first].point ||
              nodes[i].flavor != nodes[first].flavor)
          {
            start = k;
            first = i;
            right = j;
          }
          else
          {
            bridgeScratch = !stats.matrixSums && !stats.scalarSums;
            bridges[start] = {first,true};
            bridges[k] = {i,false};
          }
        }
        else if (s.kind == Step::combine) bare[s.out] = none;
        else if (s.kind == Step::currentLoop) start = none;
      }
    }

    // Rewrite only alternating v3 two-point cycles. An elementary path
    // is a node followed by the line to the other endpoint, even when
    // their two numerical times happen to coincide.
    void optimizeCrossTime(std::vector<List> cycles, bool factor, bool groupByRight = false)
    {
      struct PairGroup
      {
        std::set<Id> left, right;
        std::vector<std::array<Id,3>> terms;
      };
      const auto projected = [&](Id i) { return !formulas[i].empty(); };
      std::map<Ends,PairGroup> groups;
      List twos, fours, sixes, eights;
      for (Id i = 0; i < cycles.size(); ++i)
      {
        const auto& c = cycles[i];
        if (c.size() != 2 && c.size() != 4 && c.size() != 6 && c.size() != 8) return;
        for (Id j = 0; j < c.size(); ++j)
          if (nodes[c[j]].point == nodes[c[(j+1)%c.size()]].point) return;
        if (c.size() == 2) twos.push_back(i);
        else if (std::none_of(c.begin(), c.end(), projected))
          (c.size() == 4 ? fours : c.size() == 6 ? sixes : eights).push_back(i);
        else
        {
          if (c.size() != 4) return;
          Id k = 0;
          while (k < 4 && !(projected(c[k]) && projected(c[(k+1)%4]))) ++k;
          if (k == 4 || projected(c[(k+2)%4]) || projected(c[(k+3)%4])) return;
          const Id a = c[k], b = c[(k+1)%4];
          auto& g = groups[{c[(k+2)%4], c[(k+3)%4]}];
          g.left.insert(a);
          g.right.insert(b);
          g.terms.push_back({i,a,b});
        }
      }

      if (groups.empty() && sixes.empty() && eights.empty()) return;
      if (factor) four.blocks = groups.size();
      std::vector<List*> sixCycles;
      for (Id i : sixes) sixCycles.push_back(&cycles[i]);
      cutCycles<3>(sixCycles, true);
      std::vector<List*> eightCycles;
      for (Id i : eights)
      {
        auto& c = cycles[i];
        if (nodes[c[0]].point != 1) std::rotate(c.begin(),c.begin()+1,c.end());
        eightCycles.push_back(&c);
      }
      cutCycles<4,2>(eightCycles, true);

      std::vector<Path> dag;
      std::vector<Ends> roots(cycles.size(), Ends{none,none});
      std::map<Ends,Id> joins;
      List leaf(nodes.size(), none);
      for (Id i = 0; i < lines.size(); ++i)
      {
        const Id id = lines[i][0];
        leaf[id] = dag.size();
        dag.push_back({1, i, Id(3-nodes[id].point)});
      }
      const auto join = [&](Id a, Id b) {
        auto [it, fresh] = joins.try_emplace(Ends{a,b}, dag.size());
        if (fresh) dag.push_back({std::max(Id(1),dag[a].length) + std::max(Id(1),dag[b].length), a, b});
        return it->second;
      };
      const auto pair = [&](Id a, Id b) { return join(leaf[a], leaf[b]); };
      for (Id i : twos) roots[i] = {leaf[cycles[i][0]], leaf[cycles[i][1]]};
      for (Id i : fours)
      {
        const auto& c = cycles[i];
        const Id k = nodes[c[0]].point == 1 ? 0 : 1;
        roots[i] = {pair(c[k],c[k+1]), pair(c[k+2],c[(k+3)%4])};
      }
      for (Id i : sixes)
      {
        const auto& c = cycles[i];
        const auto triple = [&](Id k) {
          const Id a = c[k], b = c[k+1], d = c[k+2];
          return nodes[a].point == 1 ? join(pair(a,b),leaf[d]) : join(leaf[a],pair(b,d));
        };
        roots[i] = {triple(0),triple(3)};
      }
      // Reuse ordered pairs across four-, six- and eight-cycles. Each
      // half of an eight-cycle is a product of two such pairs. Its last
      // contraction is the bilinear trace of the two halves.
      std::vector<Ends> links;
      for (Id i : eights)
      {
        const auto& c = cycles[i];
        const auto half = [&](Id k) {
          const Id left = pair(c[k],c[k+1]);
          const Id right = pair(c[k+2],c[k+3]);
          return join(left,right);
        };
        roots[i] = {half(0),half(4)};
        links.push_back(roots[i]);
      }
      const auto [plain, rank] = plainOrder(dag, roots, fours, sixes);
      List longOrder;
      for (Id k : cluster(dag,links,4)) longOrder.push_back(eights[k]);

      // A projected four-cycle can be folded only if it occurs by
      // itself. A spectator trace would be part of the signature too.
      std::map<Id,std::vector<std::pair<Id,Complex>>> weights;
      std::set<Id> coupled;
      if (factor)
        for (Id r = 0; r < rows.size(); ++r)
          for (const auto& [id, w] : rows[r])
          {
            const auto& term = products[id];
            if (term.size() == 1) weights[term.front()].emplace_back(r,w);
            else coupled.insert(term.begin(),term.end());
          }

      // Combine complete elemental-line products, after the outgoing
      // flavors and times have been bound. Intern identical sums across
      // spectator pairs. They cost O(N^2), not a new O(N^3) product.
      std::map<std::tuple<Id,Id,Phase>,Id> combinations;
      const auto combine = [&](Id id, const Weights::Classes& classes) {
        Id result = leaf[id];
        if (classes.empty()) return result;
        for (const auto& [other, phase] : classes.at(id))
        {
          const Id rhs = leaf[other];
          auto [it, fresh] = combinations.try_emplace(std::tuple{result,rhs,phase}, dag.size());
          if (fresh) dag.push_back({0,result,rhs,phase});
          result = it->second;
        }
        return result;
      };

      // tr(A B C D) = tr(((C D) A) B) = tr((B (C D)) A).
      // Choose the cheaper side after folding both coefficient axes.
      Id reduced = 0, skipped = 0;
      std::map<Id,List> projectedGroups;
      std::vector<Ends> shared;
      for (const auto& [cd, group] : groups)
      {
        Weights::Classes left, right;
        if (factor)
        {
          Weights w;
          bool eligible = true;
          for (auto [i,a,b] : group.terms)
          {
            if (coupled.contains(i) || !weights.contains(i)) { eligible = false; break; }
            for (const auto& [r,z] : weights.at(i)) w.add(r,a,b,z);
          }
          if (eligible)
          {
            left = Weights::factor(w.left);
            right = Weights::factor(w.right);
            if (left.size() < group.left.size() || right.size() < group.right.size()) ++reduced;
          }
        }
        const bool extendLeft = left.empty() ? group.left.size() <= group.right.size()
                                             : left.size() <= right.size();
        const Id p = pair(cd[0],cd[1]);
        auto& block = projectedGroups[p];
        for (auto [i,a,b] : group.terms)
        {
          // Only representatives are scheduled. The other scalar
          // slots stay zero. The original row weights remain intact.
          if (!left.empty() && (!left.contains(a) || !right.contains(b))) { ++skipped; continue; }
          const Id x = combine(a,left), y = combine(b,right);
          roots[i] = extendLeft ? Ends{join(p,x), y} : Ends{join(y,p), x};
          block.push_back(i);
        }
        std::sort(block.begin(), block.end(), [&](Id a, Id b) { return roots[a] < roots[b]; });
        if (rank.contains(p)) shared.push_back({rank.at(p),p});
      }
      if (factor && !reduced) return;
      std::sort(shared.begin(),shared.end());

      // Reusing a pair across the boundary extends its lifetime. Keep
      // the earliest consumers first. Rebuild the other pairs when
      // needed so that matrix storage stays within the streaming bound.
      List unshared;
      for (const auto& [p, block] : projectedGroups)
        if (!rank.contains(p)) unshared.push_back(p);
      if (groupByRight)
        std::sort(unshared.begin(), unshared.end(), [&](Id a, Id b) {
          return Ends{dag[a].b,dag[a].a} < Ends{dag[b].b,dag[b].a};
        });
      const Id limit = peak;
      const auto tryPlan = [&](Id keep) {
        auto trial = dag;
        auto sequence = twos;
        for (Id p : unshared)
        {
          const auto& block = projectedGroups.at(p);
          sequence.insert(sequence.end(), block.begin(), block.end());
        }
        // Process pairs that will be rebuilt first. Within each part,
        // group by the second node to release projected lines early.
        List indices(shared.size());
        std::iota(indices.begin(), indices.end(), Id(0));
        const auto key = [&](Id j) {
          const auto& p = dag[shared[j][1]];
          return std::tuple{j < keep, p.b, p.a};
        };
        std::sort(indices.begin(), indices.end(), [&](Id a, Id b) { return key(a) < key(b); });
        for (Id j : indices)
        {
          const Id p = shared[j][1];
          const auto& block = projectedGroups.at(p);
          sequence.insert(sequence.end(), block.begin(), block.end());
          if (j < keep) continue;
          const Id copy = trial.size();
          trial.push_back(dag[p]);
          for (Id i : block)
          {
            auto& t = trial[roots[i][0]];
            if (t.a == p) t.a = copy;
            if (t.b == p) t.b = copy;
          }
        }
        sequence.insert(sequence.end(),plain.begin(),plain.end());
        sequence.insert(sequence.end(),longOrder.begin(),longOrder.end());
        std::vector<Step> steps;
        const Id high = linearize(trial,roots,sequence,steps);
        auto plan = planStream(steps,high);
        if (!eights.empty() && groups.empty())
        {
          // A rare elemental often fixes a whole momentum orbit. Group
          // traces by their multiset of vertices, rarest first, across
          // all lengths so that pairs can die before the last eight-cycle.
          List frequency(nodes.size());
          for (const auto& cycle : cycles)
            for (Id v : cycle) ++frequency[v];
          auto keys = cycles;
          const auto less = [&](Id a, Id b) {
            return std::tuple{frequency[a], nodes[a].point, a}
                 < std::tuple{frequency[b], nodes[b].point, b};
          };
          for (auto& key : keys) std::sort(key.begin(),key.end(),less);
          std::stable_sort(sequence.begin(),sequence.end(),[&](Id a, Id b) {
            return std::lexicographical_compare(keys[a].begin(),keys[a].end(),
                                                keys[b].begin(),keys[b].end(),less);
          });
          std::vector<Step> alternative;
          const Id h = linearize(trial,roots,sequence,alternative);
          auto candidate = planStream(alternative,h);
          if (candidate.slots < plan.slots)
          {
            steps.swap(alternative);
            plan = std::move(candidate);
          }
        }
        if (plan.slots > limit) return false;
        const Id cubic = trial.size() - combinations.size();
        if (cubic < paths || (cubic == paths && (groupByRight || skipped > four.savedTraces)))
        {
          peak = plan.slots;
          paths = cubic;
          four.reduced = reduced;
          four.savedTraces = skipped;
          four.combinations = combinations.size();
          cross.kept = keep;
          cross.rebuilt = shared.size()-keep;
          program.swap(steps);
          source = std::move(plan.source);
          sink = std::move(plan.sink);
        }
        return true;
      };
      // Probe both extremes, then bisect the prefix length. Changes
      // in group order can move the peak, so this is a heuristic.
      // Only accept improvements checked by the full slot allocator.
      if (tryPlan(shared.size()) || shared.empty() || !tryPlan(0)) return;
      Id low = 0, high = shared.size();
      while (high-low > 1)
      {
        const Id mid = low + (high-low)/2;
        if (tryPlan(mid)) low = mid;
        else high = mid;
      }
    }

  public:
    enum class Strategy { shared, endpoints, recurrence, antisymmetric, streaming, crossTime,
                          exactFour, exactFourSpin, backwardSpin };

    struct StreamStats
    {
      pfaffian_detail::SpinDemand::Counts backward;
      Id sourceBuilds = 0, sourceReuses = 0, sinkBuilds = 0;
      Id sourceProducts = 0, sinkProducts = 0;
      Id spinProducts = 0, spinBridges = 0, spinPairs = 0;
      CrossStats cross;
      FourStats four;
      Id paths = 0, slots = 0;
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
      backward = strategy == Strategy::backwardSpin;
      spinBlocks = strategy == Strategy::exactFourSpin || backward;
      const bool factor = strategy == Strategy::exactFour || spinBlocks;
      const bool optimize = strategy == Strategy::crossTime || factor;
      streaming = strategy == Strategy::streaming || optimize;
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
      // Keep canonical trace order for the alternative plan. Both plans
      // write into the same scalar slots and use the same coefficients.
      std::vector<List> original;
      if (optimize) original = cycles;
      if (stats.exteriorTensors)
      {
        std::vector<List*> alternating;
        for (auto& c : cycles)
        {
          if (c.size() != 6) continue;
          Id i = 0;
          while (i < 6 && nodes[c[i]].point == int(1+i%2)) ++i;
          if (i == 6) alternating.push_back(&c);
        }
        cutCycles<3>(alternating, false);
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
      if (optimize)
      {
        cross.originalPaths = paths;
        cross.originalPeak = peak;
        if (factor)
        {
          optimizeCrossTime(original, false);
          four.originalPaths = paths;
          optimizeCrossTime(original, true);
          if (spinBlocks)
          {
            // Try grouping more bare pairs by right factor, keeping
            // the accepted path count and storage as hard limits.
            optimizeCrossTime(std::move(original), four.reduced != 0, true);
            planBridges();
          }
        }
        else optimizeCrossTime(std::move(original), false);
      }
    }
    const auto& fourCycleStats() const { return four; }
    const auto& crossTimeStats() const { return cross; }
    const auto& endpointStats() const { return stats; }
    Id endpointMatrixBound() const
    {
      // Local paths use two work matrices. A streaming four-meson
      // projection has one further output while retaining the suffixes.
      // A bare bridge with no projections needs its own scratch slot.
      if (!traces) return 0;
      if (streaming) return source.outputs.size() + (stats.matrixSums || stats.scalarSums ? 2 : 0)
                            + (source.fourth || sink.fourth || bridgeScratch ? 1 : 0);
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
      stats.cross = cross;
      stats.four = four;
      stats.paths = paths;
      stats.slots = peak;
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
    using Demand = pfaffian_detail::SpinDemand;
    using Blocks = pfaffian_detail::SpinBlocks;
    struct SpinPlan
    {
      Demand graph;
      Endpoints::ProjectionSpin source, sink;
      struct Entry
      {
        Id value = none, bridge = none;
        bool useBridge = false;
        Blocks::Mask closure = Blocks::full;
      };
      std::vector<Entry> steps;
    };

    // Assign a new logical value at every slot write, then propagate the
    // union of consumer demands in reverse. No spin choice persists from a
    // previous sink. Only the already-built source matrices may be reused.
    template<class Data>
    void planSpins(SpinPlan& plan, const Times& times, Workspace<Data>& workspace,
                   Demand::Counts& counts) const
    {
      auto& graph = plan.graph;
      auto& data = workspace.data;
      const int n = workspace.n;
      List bare(nodes.size(), none), projected(nodes.size(), none);
      const auto elemental = [&](Id id) {
        const auto& node = nodes[id];
        if (bare[id] == none)
          bare[id] = graph.input(data.elemental(node.vertex, times[node.point]), n);
        return bare[id];
      };
      std::map<std::tuple<char,int,int>,Id> props;
      const auto line = [&](Id id, Id dest) {
        const auto& node = nodes[id];
        const int t = times[node.point], u = times[dest];
        auto [it, fresh] = props.try_emplace(std::tuple{node.flavor,t,u});
        if (fresh) it->second = graph.input(data.propagator(node.flavor,t,u), n);
        return it->second;
      };

      // Follow the same shared U_i, U_j M_k and U_i (U_j M_k) products
      // as project(). A local two-cycle also consumes the corresponding U's.
      const auto project = [&](const Endpoints::Projection& p, Endpoints::ProjectionSpin& ids) {
        ids.graph = &graph;
        ids.counts = &counts;
        for (auto [id,slot] : p.prefixes)
          ids.prefixes[id] = graph.product(elemental(id), line(id,nodes[id].point));
        for (Id id : p.outputs)
          for (const auto& term : formulas[id])
          {
            for (const auto& cycle : term.loops)
              if (cycle.size() == 2)
                graph.trace(ids.prefixes.at(cycle[0]), ids.prefixes.at(cycle[1]));
            const auto& path = term.path;
            const auto k = path.size();
            Id value;
            if (k == 1) value = elemental(path.front());
            else
            {
              if (k < 2 || k > 4) throw std::logic_error("Unexpected projected path length");
              const Id j = path[k-2], last = path.back();
              auto [pair,fresh] = ids.pairs.try_emplace(std::pair{j,last});
              if (fresh) pair->second = graph.product(ids.prefixes.at(j), elemental(last));
              value = pair->second;
              if (k >= 3)
              {
                const Id middle = path[k-3];
                auto [triple,add] = ids.triples.try_emplace(std::array{middle,j,last});
                if (add) triple->second = graph.product(ids.prefixes.at(middle), value);
                value = triple->second;
              }
              if (k == 4)
              {
                auto [quad,add] = ids.quads.try_emplace(std::array{path[0],path[1],j,last});
                if (add) quad->second = graph.product(ids.prefixes.at(path[0]),value);
                value = quad->second;
              }
            }
            auto& total = projected[id];
            total = total == none ? value : graph.sum(total,value);
          }
      };
      if (workspace.projected.empty())
      {
        project(source, plan.source);
        // A later sink can request a different subset of these blocks.
        for (Id id : source.outputs) graph.keep(projected[id]);
      }
      else
        for (Id id : source.outputs)
          projected[id] = graph.input(*workspace.projected[id], n);
      project(sink, plan.sink);

      List slot(peak,none);
      plan.steps.resize(program.size());
      Id bridge = none;
      for (Id k = 0; k < program.size(); ++k)
      {
        const auto& [kind,out,a,b,phase] = program[k];
        auto& op = plan.steps[k];
        if (kind == Step::elementalLine)
        {
          const auto [id,current] = lines[a];
          const Id m = projected[id] == none ? elemental(id) : projected[id];
          op.value = slot[out] = graph.product(m, line(id,b));
        }
        else if (kind == Step::combine)
          op.value = slot[out] = graph.sum(slot[a],slot[b]);
        else if (kind == Step::multiply)
        {
          if (!bridges.empty() && bridges[k].build)
          {
            // Compare both associations in units of dense N^3 work. Share
            // P (M_j Q) only if the savings over the group pay for it.
            const Id id = bridges[k].node, p = line(id,3-nodes[id].point);
            const auto right = graph.mask(slot[b]), prop = graph.mask(p);
            const auto shared = Blocks::product(prop,right);
            Id savings = 0;
            for (Id j = k; j < bridges.size() && (j == k || !bridges[j].build); ++j)
              if (bridges[j].node != none)
              {
                const auto m = graph.mask(elemental(bridges[j].node));
                const Id normal = Blocks::cost(Blocks::product(m,prop),right,Blocks::full);
                const Id grouped = Blocks::cost(m,shared,Blocks::full);
                if (grouped < normal) savings += normal - grouped;
              }
            bridge = savings > Blocks::cost(prop,right,shared) ? graph.product(p,slot[b]) : none;
            op.bridge = bridge;
          }
          if (bridge != none && bridges[k].node != none)
          {
            const Id m = elemental(bridges[k].node);
            if (Blocks::cost(graph.mask(m),graph.mask(bridge),Blocks::full) <
                Blocks::cost(graph.mask(slot[a]),graph.mask(slot[b]),Blocks::full))
            {
              op.useBridge = true;
              op.value = slot[out] = graph.product(m,bridge);
              continue;
            }
          }
          op.value = slot[out] = graph.product(slot[a],slot[b]);
        }
        else if (kind == Step::diagonal) graph.diagonal(slot[a]);
        else if (kind == Step::close) op.closure = graph.trace(slot[a],slot[b]);
        else if (kind == Step::currentLoop) bridge = none;
        else throw std::logic_error("Unexpected current in backward spin schedule");
      }
      graph.propagate();
    }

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
      SpinPlan plan;
      const bool prune = backward && n % 4 == 0;
      if (prune)
      {
        workspace.localCounts = &counts.backward;
        workspace.localSpins = &counts.spinProducts;
        planSpins(plan, times, workspace, counts.backward);
      }
      if (streaming)
      {
        auto* spins = spinBlocks ? &counts.spinProducts : nullptr;
        if (workspace.projected.empty())
        {
          workspace.projected.resize(nodes.size());
          workspace.source.resize(source.outputs.size());
          counts.sourceProducts = workspace.project(source, times[2], workspace.source, spins,
                                                     prune ? &plan.source : nullptr);
          counts.sourceBuilds = source.outputs.size();
        }
        else counts.sourceReuses += source.outputs.size();
        counts.sinkProducts += workspace.project(sink, times[1],
                                    std::span<Tensor>(buffer).last(sink.outputs.size()), spins,
                                    prune ? &plan.sink : nullptr);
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
      for (Id k = 0; k < steps.size(); ++k)
      {
        const auto& [kind, out, a, b, phase] = steps[k];
        if (kind == Step::elementalLine)
        {
          const auto [first, current] = lines[a];
          const auto& node = nodes[first];
          const int t = times[node.point];
          const auto multiplyLine = [&](const Tensor& line) {
            const auto apply = [&](const Tensor& m) {
              if (m.size() != volume || line.size() != volume)
                throw std::invalid_argument("Invalid meson or perambulator shape");
              if (prune)
              {
                if (plan.graph.multiply(plan.steps[k].value, m, line, buffer[out], n, counts.backward))
                  ++counts.spinProducts;
              }
              else if (spinBlocks && formulas[first].empty() &&
                  pfaffian_detail::spinMultiply(m, line, buffer[out], n, true))
                ++counts.spinProducts;
              else pfaffian_detail::multiply(m, line, buffer[out], n);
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
        else if (kind == Step::combine)
        {
          buffer[out].resize(volume);
          const Complex scale(phase[0],phase[1]);
          for (Id i = 0; i < volume; ++i)
            buffer[out][i] = buffer[a][i] + scale*buffer[b][i];
        }
        else if (kind == Step::multiply)
        {
          if (prune)
          {
            const auto& op = plan.steps[k];
            if (op.bridge != none)
            {
              const auto& node = nodes[bridges[k].node];
              const auto& p = data.propagator(node.flavor, times[node.point], times[3-node.point]);
              if (plan.graph.multiply(op.bridge, p, buffer[b], workspace.path, n, counts.backward))
                ++counts.spinProducts;
              ++counts.spinBridges;
            }
            if (op.useBridge)
            {
              const auto& node = nodes[bridges[k].node];
              const auto& m = data.elemental(node.vertex, times[node.point]);
              if (plan.graph.multiply(op.value, m, workspace.path, buffer[out], n, counts.backward))
                ++counts.spinProducts;
              ++counts.spinPairs;
            }
            else if (plan.graph.multiply(op.value, buffer[a], buffer[b], buffer[out], n, counts.backward))
              ++counts.spinProducts;
            continue;
          }
          if (!bridges.empty() && &steps == &program && bridges[k].node != none)
          {
            const auto& node = nodes[bridges[k].node];
            const int t = times[node.point];
            if (bridges[k].build)
            {
              const auto& p = data.propagator(node.flavor, t, times[3-node.point]);
              pfaffian_detail::multiply(workspace.check(p), buffer[b], workspace.path, n);
              ++counts.spinBridges;
            }
            if (pfaffian_detail::spinMultiply(data.elemental(node.vertex, t), workspace.path,
                                              buffer[out], n, true))
            {
              ++counts.spinProducts;
              ++counts.spinPairs;
              continue;
            }
          }
          pfaffian_detail::multiply(buffer[a], buffer[b], buffer[out], n);
        }
        else if (kind == Step::diagonal)
          for (int i = 0; i < n; ++i) values[out] += buffer[a][i*n+i];
        else if (prune && plan.steps[k].closure != Blocks::full)
        {
          const int modes = n/4;
          for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
              if (plan.steps[k].closure & (1u << (4*i+j)))
                for (int r = i*modes; r < (i+1)*modes; ++r)
                  for (int c = j*modes; c < (j+1)*modes; ++c)
                    values[out] += buffer[a][r*n+c] * buffer[b][c*n+r];
        }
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
