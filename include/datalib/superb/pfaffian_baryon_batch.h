#pragma once

#include <datalib/superb/pfaffian_sum.h>
#include <datalib/superb/pfaffian_baryon_triangle.h>
#include <datalib/superb/pfaffian_baryon_lang.h>
#include <compare>
#include <numeric>
#include <span>
#include <set>
#include <tuple>
#include <type_traits>

namespace Hadron
{
  // Batch of smeared two-point functions. A term contains one baryon
  // on each side with up to four mesons, or two or three on each side
  // without mesons. The default contraction treats each baryon as an
  // ordered tensor. Only the opt-in D0 approximation requires nearly
  // alternating mode tensors.
  class PfaffianBaryonBatch
  {
    using Complex = std::complex<double>;
    using Tensor = PfaffianBlocks::Tensor;
    using Times = Datalib::Model::Array1dO<int>;
    using Vertex = HadronDispVertex_t;
    using Triple = std::array<int,3>;
    using List = std::vector<int>;
    static constexpr int none = -1;
    static constexpr int maxLines = 9;
    using Wiring = std::array<int,maxLines>;
    using Labels = std::array<char,maxLines>;
    static constexpr Triple distinct{0,1,2};
    const bool project;

  public:
    using Sampling = pfaffian_detail::baryon_lang::Request;
    enum class Complete { exact, alternatingD0 };
    struct Stats
    {
      std::size_t layouts = 0, subsets = 0, pairings = 0, products = 0;
      std::size_t pauli = 0, sectors = 0, representatives = 0, triples = 0, complete = 0;
      std::size_t paths = 0, loops = 0, singles = 0, exchanges = 0, reductions = 0;
    };
    // Opt-in cap for the dense work arrays of the ordered recurrence.
    struct Workspace { std::size_t bytes; int tile = 64; bool streamPaths = false; bool shareD0 = false; };
    struct Counts
    {
      std::size_t transformed = 0, triangles = 0, squareWords = 0;
      double projectionResidual = 0., d0Defect = 0.;
      std::size_t workspaceBytes = 0, pathBlocks = 0, pathDepth = 0;
      int tileWidth = 0;
      pfaffian_detail::baryon_lang::Estimate estimate;
      std::size_t first = 0, second = 0, joins = 0, peakExchange = 0;
    };

  private:
    Stats stats;
    struct Node
    {
      Vertex vertex;
      int point;
      Triple group;
      bool operator==(const Node&) const = default;
    };
    std::vector<Node> nodes;

    // One step represents P or P M followed by a shorter path.
    struct Path
    {
      char flavor;
      int from, to, meson, tail;
      auto operator<=>(const Path&) const = default;
    };
    std::vector<Path> paths;
    std::vector<std::pair<int,int>> loops;
    List activePaths, activeLoops, activeBaryons;
    std::size_t singleSlots = 0, exchangeSlots = 0;

    // For a complete attachment, dest[i] is the destination of leg i.
    // For exchange, dest[k] is the *unused* leg of this source. Leg k
    // goes to the free leg of the other source instead.
    struct Attachment
    {
      int sink, source;
      Triple dest, line;
      auto operator<=>(const Attachment&) const = default;
    };
    struct Reduction
    {
      int sink, k, source;
      Triple dest;
      int first, second;
      auto operator<=>(const Reduction&) const = default;
    };
    static Reduction cut(const Attachment& a, int k)
    {
      return {a.sink,k,a.source,a.dest,a.line[(k+1)%3],a.line[(k+2)%3]};
    }

    struct Three
    {
      Triple sink, source;
      Wiring line, to;
      auto operator<=>(const Three&) const = default;

      // One row for each sink, with columns in source order.
      std::array<Triple,3> multiplicities() const
      {
        std::array<Triple,3> counts{};
        for (int i = 0; i < 9; ++i) ++counts[i/3][to[i]/3];
        return counts;
      }
    };
    std::vector<Three> triples;
    List activeTriples;

    struct Product
    {
      int single = none, other = none, exchange = none, triple = none;
      List loops;
      auto operator<=>(const Product&) const = default;
    };
    struct Closures
    {
      std::vector<std::pair<int,int>> direct, cross; // final path and result ID
    };
    std::vector<std::vector<std::pair<Product,Complex>>> rows;
    std::map<Reduction,Closures> work;
    std::vector<std::vector<std::pair<int,int>>> partners;

    // Cache the cofactor recursion by the original flavor masks in
    // tensor-axis order. Each state fixes the next row by its cardinality.
    using Masks = std::array<unsigned,maxLines>;
    struct Permutation
    {
      std::array<int,maxLines> to{};
      int sign = 1;
    };
    using Permutations = std::vector<Permutation>;
    struct Compiler
    {
      PfaffianBaryonBatch& plan;
      std::map<std::pair<int,Masks>,Permutations> layouts;
      std::map<Path,int> pathIds;
      std::map<std::pair<int,int>,int> loopIds, exchangeIds;
      std::map<Attachment,int> singleIds;
      std::map<std::pair<Reduction,int>,int> crossIds;

      std::map<Three,int> threeIds;

      struct Sector
      {
        List sink, source, mesons;
        Masks masks{};
        Labels flavor{};
        auto operator<=>(const Sector&) const = default;
      };
      std::map<Sector,PfaffianSum::Coefficient> sectors;

      explicit Compiler(PfaffianBaryonBatch& batch) : plan(batch) {}

      const Permutations& expand(const Masks& allowed, int n)
      {
        auto [it,fresh] = layouts.try_emplace(std::pair{n,allowed});
        if (!fresh) return it->second;
        ++plan.stats.layouts;
        std::vector<Permutations> cache(1u<<n);
        std::vector<bool> ready(cache.size());
        cache[0].emplace_back();
        ready[0] = true;
        const auto solve = [&](auto&& self, unsigned mask) -> const Permutations& {
          if (ready[mask]) return cache[mask];
          ready[mask] = true;
          ++plan.stats.subsets;
          const int row = n - std::popcount(mask);
          for (auto bits = mask & allowed[row]; bits; bits &= bits-1)
          {
            const int col = std::countr_zero(bits);
            const unsigned bit = 1u << col;
            const bool odd = std::popcount(mask & (bit-1)) % 2;
            for (const auto& tail : self(self,mask^bit))
            {
              auto& p = cache[mask].emplace_back(tail);
              p.to[row] = col;
              if (odd) p.sign = -p.sign;
            }
          }
          return cache[mask];
        };
        solve(solve,(1u<<n)-1);
        it->second = std::move(cache.back());
        return it->second;
      }

      int node(const Vertex& v, int point, Triple group = distinct)
      {
        for (int i = 0; i < int(plan.nodes.size()); ++i)
          if (plan.nodes[i].point == point && plan.nodes[i].group == group && plan.nodes[i].vertex == v) return i;
        plan.nodes.push_back({v,point,group});
        return int(plan.nodes.size())-1;
      }

      int path(const Path& key)
      {
        auto [it,added] = pathIds.try_emplace(key,pathIds.size());
        if (added) plan.paths.push_back(key);
        return it->second;
      }

      using Polynomial = std::map<Product,PfaffianSum::Coefficient>;
      void collect(const PfaffianTerm& term, const CorrPfaffianHeader& h)
      {
        const auto& w = term.word;
        const auto& pairing = term.pairing;
        Sector sector;
        auto& [sink,source,mesons,masks,flavor] = sector;
        List q, bar, qm, bm;
        struct Block
        {
          int vertex;
          std::array<char,3> original;
          Triple slots;
        };
        std::array<std::vector<Block>,2> blocks;
        const auto count = std::count_if(w.vertices.begin(),w.vertices.end(),[](const auto& v) {
          return v.second.first.type == 'B';
        });
        const bool project = plan.project || count == 6;
        for (const auto& [id,entry] : w.vertices)
        {
          const auto& [v,point] = entry;
          if (!v.smearedP || (point != 1 && point != 2) ||
              (v.type != 'M' && v.type != 'B'))
            throw std::invalid_argument("Expected smeared two-point baryons and mesons");
          const auto slots = pfaffian_detail::fieldSlots(w,id,v.type == 'B' ? 3 : 2);
          if (v.type == 'M')
          {
            mesons.push_back(node(v,point));
            bm.push_back(slots[0]);
            qm.push_back(slots[1]);
          }
          else
          {
            if (v.creation_op != (point == 2))
              throw std::invalid_argument("Expected baryons at sink and antibaryons at source");
            Block block{};
            Triple group = distinct;
            for (int i = 0; i < 3; ++i)
            {
              block.slots[i] = slots[i];
              block.original[i] = w.prod[slots[i]].flavor;
              for (int j = 0; project && j < i; ++j)
                if (block.original[i] == block.original[j]) group[i] = group[j];
            }
            block.vertex = node(v,point,group);
            blocks[point-1].push_back(block);
          }
        }
        // Moving a complete baryon past another is odd. Sort first,
        // then let order() include that sign exactly once. Identical
        // odd operators at one endpoint have zero exterior product.
        bool duplicate = false;
        for (int side = 0; side < 2; ++side)
        {
          auto& items = blocks[side];
          const auto key = [](const Block& a) { return std::tie(a.vertex,a.original); };
          if (project) std::sort(items.begin(),items.end(),[&](const Block& a,const Block& b) {
            return key(a) < key(b);
          });
          for (std::size_t i = 0; i < items.size(); ++i)
          {
            if (project && i && key(items[i]) == key(items[i-1])) duplicate = true;
            const auto& a = items[i];
            (side ? source : sink).push_back(a.vertex);
            auto& ids = side ? bar : q;
            ids.insert(ids.end(),a.slots.begin(),a.slots.end());
          }
        }
        if (sink.size() != source.size() ||
            !((sink.size() == 1 && mesons.size() <= 4) ||
              ((sink.size() == 2 || sink.size() == 3) && mesons.empty())))
          throw std::invalid_argument("Expected one baryon pair with up to four mesons or two or three bare pairs");
        if (!pairing.sign) return;
        q.insert(q.end(),qm.begin(),qm.end());
        bar.insert(bar.end(),bm.begin(),bm.end());
        int sign = pairing.sign;
        const auto r = pfaffian_detail::order(q,pairing.rows,sign);
        const auto c = pfaffian_detail::order(bar,pairing.columns,sign);
        if (duplicate) { ++plan.stats.pauli; return; }
        const int n = q.size();
        for (int i = 0; i < n; ++i)
        {
          const auto& allowed = pairing.allowed_columns.at(r[i]);
          for (int j = 0; j < n; ++j)
            if (std::binary_search(allowed.begin(),allowed.end(),c[j])) masks[i] |= 1u<<j;
          flavor[i] = pfaffian_detail::lineFlavor(w.prod[q[i]].flavor,h);
        }
        sectors[sector] += double(sign)*term.weight;
      }

      // Quotient by independent permutations of equal-flavor slots at
      // each vertex. Ordered images AND ordered preimages pick exactly
      // one representative. A bundle of r parallel identical lines has
      // a diagonal S_r stabilizer, so divide the projected tensors by r!.
      int stabilizer(const Sector& s, const Permutation& p, int n) const
      {
        Wiring inverse;
        for (int i = 0; i < n; ++i) inverse[p.to[i]] = i;
        int divisor = 1;
        for (int side = 0; side < 2; ++side)
        {
          const auto& ends = side ? s.source : s.sink;
          const auto& image = side ? inverse : p.to;
          for (int v = 0; v < int(ends.size()); ++v)
          {
            const auto& group = plan.nodes[ends[v]].group;
            for (int i = 1; i < 3; ++i)
            {
              const int a = image[3*v+i];
              int same = 1;
              for (int j = 0; j < i; ++j)
                if (group[i] == group[j])
                {
                  const int b = image[3*v+j];
                  if (a < b) return 0;
                  if (!side && a < int(3*s.source.size()) && a/3 == b/3) ++same;
                }
              divisor *= same;
            }
          }
        }
        return divisor;
      }

      void reduce(const Sector& sector, Complex weight, Polynomial& row)
      {
        const auto& [sink,source,mesons,masks,flavor] = sector;
        const int offset = 3*sink.size(), n = offset+mesons.size();
        ++plan.stats.sectors;
        for (const auto& perm : expand(masks,n))
        {
          ++plan.stats.pairings;
          const int divisor = stabilizer(sector,perm,n);
          if (!divisor) continue;
          ++plan.stats.representatives;
          const Complex factor = weight * (double(perm.sign)/divisor);
          Product product;
          if (sink.size() == 3)
          {
            Three t;
            std::copy_n(sink.begin(),3,t.sink.begin());
            std::copy_n(source.begin(),3,t.source.begin());
            t.to = perm.to;
            for (int i = 0; i < n; ++i) t.line[i] = path({flavor[i],1,2,none,none});
            auto [it,added] = threeIds.try_emplace(t,threeIds.size());
            if (added) plan.triples.push_back(t);
            product.triple = it->second;
            row[product] += factor;
            continue;
          }
          unsigned left = (1u<<mesons.size())-1;
          const auto point = [&](int j) { return plan.nodes[mesons[j-offset]].point; };
          // Walk to an antiquark slot of a source baryon, or back to
          // the anchor of a closed meson loop. The determinant sign
          // already includes insertions, loop signs and baryon exchange.
          const auto walk = [&](auto&& self, int i, int stop, int& end) -> int {
            const int j = perm.to[i];
            const int from = i < offset ? 1 : point(i);
            if (j < offset || j == stop)
            {
              end = j;
              return path({flavor[i],from,j < offset ? 2 : point(j),none,none});
            }
            left &= ~(1u<<(j-offset));
            const int tail = self(self,j,stop,end);
            return path({flavor[i],from,point(j),mesons[j-offset],tail});
          };

          int halves[2]{};
          for (int s = 0; s < int(sink.size()); ++s)
          {
            Attachment a{};
            a.sink = sink[s];
            Triple target;
            for (int i = 0; i < 3; ++i)
            {
              int col;
              a.line[i] = walk(walk,3*s+i,none,col);
              target[i] = col/3;
              a.dest[i] = col%3;
            }
            const int sum = target[0]+target[1]+target[2];
            a.source = source[sum/2];
            if (sum == 0 || sum == 3)
            {
              const int id = singleIds.try_emplace(a,singleIds.size()).first->second;
              if (!s) product.single = id;
              else product.other = id;
            }
            else
            {
              const int k = std::find(target.begin(),target.end(),1-sum/2)-target.begin();
              a.dest[k] = 3-a.dest[(k+1)%3]-a.dest[(k+2)%3];
              const auto key = std::pair{cut(a,k),a.line[k]};
              halves[s] = crossIds.try_emplace(key,crossIds.size()).first->second;
            }
          }
          if (product.single == none)
          {
            const auto key = std::minmax(halves[0],halves[1]);
            product.exchange = exchangeIds.try_emplace(key,exchangeIds.size()).first->second;
          }
          else if (product.other != none && product.other < product.single)
            std::swap(product.other,product.single);

          while (left)
          {
            // Trace orientation is fixed. Only cyclic rotations agree.
            // Tied first nodes are common when a pion occurs twice.
            const auto earlier = [&](int a, int b) {
              const int first = a;
              do
              {
                const auto lhs = std::pair{mesons[a-offset],flavor[a]};
                const auto rhs = std::pair{mesons[b-offset],flavor[b]};
                if (lhs != rhs) return lhs < rhs;
                a = perm.to[a];
                b = perm.to[b];
              } while (a != first);
              return false;
            };
            const int start = offset + std::countr_zero(left);
            int best = start;
            for (int j = perm.to[start]; j != start; j = perm.to[j])
              if (earlier(j,best)) best = j;
            left &= ~(1u<<(best-offset));
            int end;
            const int line = walk(walk,best,best,end);
            const auto key = std::pair{mesons[best-offset],line};
            auto [it,fresh] = loopIds.try_emplace(key,loopIds.size());
            if (fresh) plan.loops.push_back(key);
            product.loops.push_back(it->second);
          }
          std::sort(product.loops.begin(),product.loops.end());
          row[product] += factor;
        }
      }

      void schedule()
      {
        // Omit attachments cancelled in every output row. Direct terms
        // can choose any free axis. Prefer a pair already needed by
        // exchange, then the most frequent pair across all source keys.
        std::vector<bool> single(singleIds.size()), exchange(exchangeIds.size());
        std::vector<bool> triple(threeIds.size());
        std::vector<bool> loop(plan.loops.size()), line(plan.paths.size()), baryon(plan.nodes.size());
        for (const auto& row : plan.rows)
          for (const auto& [p,w] : row)
          {
            if (p.triple != none) triple[p.triple] = true;
            if (p.single != none) single[p.single] = true;
            if (p.other != none) single[p.other] = true;
            if (p.exchange != none) exchange[p.exchange] = true;
            for (int id : p.loops) loop[id] = true;
          }
        plan.partners.resize(crossIds.size());
        for (const auto& [pair,id] : exchangeIds)
          if (exchange[id])
          {
            auto [a,b] = pair;
            plan.partners[a].emplace_back(b,id);
            if (b != a) plan.partners[b].emplace_back(a,id);
          }
        for (const auto& [key,id] : crossIds)
          if (!plan.partners[id].empty())
            plan.work[key.first].cross.emplace_back(key.second,id);
        std::map<Reduction,int> frequency;
        for (const auto& [a,id] : singleIds)
          if (single[id])
            for (int k = 0; k < 3; ++k) ++frequency[cut(a,k)];
        for (const auto& [a,id] : singleIds)
          if (single[id])
          {
            const auto score = [&](int k) {
              const auto r = cut(a,k);
              return std::pair{plan.work.contains(r),frequency.at(r)};
            };
            int k = 0;
            for (int i = 1; i < 3; ++i)
              if (score(i) > score(k)) k = i;
            plan.work[cut(a,k)].direct.emplace_back(a.line[k],id);
          }
        // Propagate demand back through the path DAG. A cancelled
        // subexpression must not trigger additional database reads.
        for (int i = 0; i < int(triple.size()); ++i)
          if (triple[i])
          {
            plan.activeTriples.push_back(i);
            const auto& t = plan.triples[i];
            for (int v : t.sink) baryon[v] = true;
            for (int v : t.source) baryon[v] = true;
            for (int id : t.line) line[id] = true;
            if (isComplete(t))
              ++plan.stats.complete;
          }
        plan.stats.triples = plan.activeTriples.size();
        for (const auto& [r,use] : plan.work)
        {
          baryon[r.sink] = baryon[r.source] = true;
          line[r.first] = line[r.second] = true;
          for (auto [p,id] : use.direct) line[p] = true;
          for (auto [p,id] : use.cross) line[p] = true;
        }
        for (int i = 0; i < int(loop.size()); ++i)
          if (loop[i])
          {
            plan.activeLoops.push_back(i);
            line[plan.loops[i].second] = true;
          }
        for (int i = int(line.size())-1; i >= 0; --i)
          if (line[i] && plan.paths[i].tail != none) line[plan.paths[i].tail] = true;
        for (int i = 0; i < int(line.size()); ++i)
          if (line[i]) plan.activePaths.push_back(i);
        for (int i = 0; i < int(baryon.size()); ++i)
          if (baryon[i]) plan.activeBaryons.push_back(i);
        plan.singleSlots = single.size();
        plan.exchangeSlots = exchange.size();
        plan.stats.singles = std::count(single.begin(),single.end(),true);
        plan.stats.exchanges = std::count(exchange.begin(),exchange.end(),true);
        plan.stats.paths = plan.activePaths.size();
        plan.stats.loops = plan.activeLoops.size();
        plan.stats.reductions = plan.work.size();
      }
    };

    // Row-major bilinear product with optional ordinary transpose.
    // Prepared creation operators include their complex phases already.
    static void gemm(bool transpose, int rows, int cols, int inner,
                     const Complex* a, const Complex* b, int ldb,
                     Complex* c, int ldc, bool add = false)
    {
      const int lda = transpose ? rows : inner;
#ifdef SUPERBBLAS_USE_CBLAS
      const Complex one{1.}, beta{add ? 1. : 0.};
      cblas_zgemm(CblasRowMajor,transpose ? CblasTrans : CblasNoTrans,CblasNoTrans,
                  rows,cols,inner,&one,a,lda,b,ldb,&beta,c,ldc);
#else
      for (int i = 0; i < rows; ++i)
      {
        if (!add) std::fill_n(c+i*ldc,cols,Complex{});
        for (int j = 0; j < inner; ++j)
        {
          const auto x = a[transpose ? j*lda+i : i*lda+j];
          for (int k = 0; k < cols; ++k) c[i*ldc+k] += x*b[j*ldb+k];
        }
      }
#endif
    }

    struct Component { Triple spin; const Tensor* tensor; Complex weight{1.}; };
    using Components = std::vector<Component>;
    static const Complex* orient(const Tensor& input, Triple axes, int m, Tensor& scratch)
    {
      if (axes == Triple{0,1,2}) return input.data();
      scratch.resize(input.size());
      int stride[] = {m*m,m,1};
      auto* out = scratch.data();
      for (int i = 0; i < m; ++i)
        for (int j = 0; j < m; ++j)
        {
          const auto* src = input.data()+i*stride[axes[0]]+j*stride[axes[1]];
          for (int k = 0; k < m; ++k) *out++ = src[k*stride[axes[2]]];
        }
      return scratch.data();
    }

    static Complex trace(const Tensor& a, const Tensor& b, int n)
    {
      Complex sum{};
      for (int k = 0; k < n; k += 16)
        for (int i = 0; i < n; ++i)
          for (int j = k; j < std::min(k+16,n); ++j)
            sum += a[i*n+j]*b[j*n+i];
      return sum;
    }

    static bool isComplete(const Three& t)
    {
      const auto a = t.multiplicities();
      return std::all_of(a.begin(),a.end(),[](Triple row){return row==Triple{1,1,1};});
    }

    static int parity(Triple p) { return p[1] == (p[0]+1)%3 ? 1 : -1; }

    // Each row permutation acts on three alternating source tensors,
    // and each column permutation on three alternating sinks. A word
    // fixed by an odd action is identically zero.
    static std::pair<Wiring,int> canonicalSpinWord(const Wiring& w)
    {
      Wiring best = w;
      int sign = 1;
      Triple i = distinct;
      do
      {
        Triple j = distinct;
        do
        {
          Wiring r;
          for (int k = 0; k < 9; ++k) r[k] = w[3*i[k/3]+j[k%3]];
          const int p = parity(i)*parity(j);
          if (r < best) { best = r; sign = p; }
          if (r == best && sign != p) sign = 0;
        } while (std::next_permutation(j.begin(),j.end()));
      } while (std::next_permutation(i.begin(),i.end()));
      return {best,sign};
    }

    // Form the alternating projection on modes only. Write each orbit
    // from one value so permuted entries have exactly opposite signs.
    static Tensor alternatingModes(const Tensor& t, int m)
    {
      Tensor out(t.size());
      const auto at = [m](int x,int y,int z) { return (x*m+y)*m+z; };
      for (int i = 0; i < m; ++i)
        for (int j = i+1; j < m; ++j)
          for (int k = j+1; k < m; ++k)
          {
            const auto z = (t[at(i,j,k)]+t[at(j,k,i)]+t[at(k,i,j)]-
                            t[at(j,i,k)]-t[at(k,j,i)]-t[at(i,k,j)])/6.;
            out[at(i,j,k)] = out[at(j,k,i)] = out[at(k,i,j)] = z;
            out[at(j,i,k)] = out[at(k,j,i)] = out[at(i,k,j)] = -z;
          }
      return out;
    }

    // Opt-in approximation for the rest G1g D0 tritium diagonal. The
    // 72 networks with a multiple edge still use the original blocks.
    // Only the five complete networks share this alternating projection.
    Complex alternatingTotal(const std::vector<Components>& baryons,
                             const std::vector<const Tensor*>& lines,
                             int m, int n, Counts& counts, const Sampling* sample) const
    {
      namespace square = pfaffian_detail::baryon_square;
      if (rows.size()!=1 || stats.complete!=5 || stats.triples!=77 || n!=4*m ||
          paths.size()!=1 || paths[0].flavor!='l' || stats.products!=stats.triples)
        throw std::invalid_argument("Alternating D0 requires the light rest tritium diagonal");

      // For the projected spin-up proton, spin 001 has coefficient
      // -sqrt(2) at the sink and +sqrt(2) at the source. Include this
      // scale (and its phase) in the reference tensor at each end.
      std::array<Tensor,2> modes;
      for (int v : activeBaryons)
      {
        const auto& node = nodes[v];
        const auto& op = node.vertex;
        if (op.name!="NucleonMG1g1MxD0J0S_J1o2_G1g1" ||
            op.mom.size()!=3 || op.mom[0] || op.mom[1] || op.mom[2])
          throw std::invalid_argument("Alternating D0 requires nucleons at rest");
        if (op.row!=1 || op.twoI_z!=1) continue;
        for (const auto& b : baryons[v])
          if (b.spin == Triple{0,0,1})
            modes[node.point-1] = alternatingModes(*b.tensor,m);
      }

      // Extract the integral spin multipliers on the alternating
      // subspace. Validate EVERY mode against the fitted component.
      std::map<int,std::vector<std::pair<Triple,int>>> spin;
      for (int v : activeBaryons)
      {
        const auto& a = modes[nodes[v].point-1];
        if (a.empty()) throw std::invalid_argument("Missing D0 reference component");
        const auto k = std::max_element(a.begin(),a.end(),[](Complex x,Complex y) {
          return std::norm(x)<std::norm(y);
        })-a.begin();
        if (!(std::abs(a[k])>0)) throw std::invalid_argument("Null D0 reference component");
        for (const auto& b : baryons[v])
        {
          const auto& t = *b.tensor;
          const double scale = std::round((t[k]/a[k]).real());
          if (!(std::abs(scale)<=2.) || *std::max_element(b.spin.begin(),b.spin.end())>1)
            throw std::invalid_argument("Unexpected D0 spin component");
          double delta = 0.;
          for (std::size_t i = 0; i < a.size(); ++i)
          {
            const double error = std::norm(t[i]-scale*a[i]);
            if (!std::isfinite(error)) throw std::invalid_argument("Nonfinite D0 residual");
            delta = std::max(delta,error);
          }
          counts.projectionResidual = std::max(counts.projectionResidual,std::sqrt(delta)/std::abs(a[k]));
          if (scale) spin[v].push_back({b.spin,int(scale)});
        }
      }
      if (!(counts.projectionResidual < 1.e-11))
        throw std::invalid_argument("D0 projection residual too large, use --slot-baryons");

      std::map<Wiring,int> weights;
      Complex common{};
      for (const auto& [product,weight] : rows.front())
      {
        const auto& t = triples.at(product.triple);
        if (!isComplete(t)) continue;
        if (common == Complex{}) common = weight;
        const int ratio = weight == common ? 1 : -1;
        if (weight != double(ratio)*common)
          throw std::invalid_argument("Expected a common signed tritium projection coefficient");
        std::array<Triple,3> si{},sj{};
        for (int k = 0; k < 9; ++k)
        {
          si[k/3][t.to[k]/3] = k%3;
          sj[t.to[k]/3][k/3] = t.to[k]%3;
        }
        int initial = ratio;
        for (int i = 0; i < 3; ++i) initial *= parity(si[i])*parity(sj[i]);
        std::array<Triple,6> selected;
        const auto rec = [&](auto&& self,int k,int factor) -> void {
          if (k < 6)
          {
            const int v = k<3 ? t.sink[k] : t.source[k-3];
            for (const auto& [s,c] : spin.at(v))
            {
              selected[k] = s;
              self(self,k+1,factor*c);
            }
            return;
          }
          Wiring w;
          for (int l = 0; l < 9; ++l)
          {
            const int r = l/3, c = l%3;
            w[l] = 2*selected[r][si[r][c]]+selected[c+3][sj[c][r]];
          }
          auto [canonical,sign] = canonicalSpinWord(w);
          weights[canonical] += factor*sign;
        };
        rec(rec,0,initial);
      }
      square::Poly polynomial;
      for (const auto& [w,c] : weights)
        if (c) polynomial.emplace(w,double(c));
      counts.squareWords = polynomial.size();
      std::array<Tensor,4> blocks;
      square::Blocks ptr;
      for (int i = 0; i < 4; ++i)
      {
        auto& a = blocks[i];
        a.resize(m*m);
        for (int j = 0; j < m; ++j)
          std::copy_n(lines[0]->data()+((i/2*m+j)*n+i%2*m),m,a.data()+j*m);
        ptr[i] = a.data();
      }
      if (sample)
      {
        counts.estimate = pfaffian_detail::baryon_lang::estimate(
            m,modes[0].data(),modes[1].data(),ptr,polynomial,common,*sample);
        return counts.estimate.value;
      }
      return common * square::evaluate(m,modes[0].data(),modes[1].data(),ptr,polynomial);
    }

    // Absorb all three propagators into each sink once per source spin
    // tuple. The remaining network consists entirely of dense m-mode
    // bonds. Its multiplicities determine the contraction order.
    std::vector<Complex> evaluateThree(const std::vector<Components>& baryons,
                                       const std::vector<const Tensor*>& lines,
                                       int m, int n, Counts& counts, Complete method) const
    {
      std::vector<Complex> values(triples.size());
      if (activeTriples.empty()) return values;
      const std::size_t cube = std::size_t(m)*m*m;
      using Transform = std::tuple<int,Triple,Triple>;
      std::map<Transform,Tensor> transformed;
      Tensor left(cube),right(cube);
      const auto dress = [&](int id, Triple paths, Triple spins) -> const Tensor& {
        auto [it,fresh] = transformed.try_emplace({id,paths,spins});
        if (!fresh) return it->second;
        ++counts.transformed;
        auto& out = it->second;
        out.resize(cube);
        for (const auto& [spin,t,weight] : baryons[id])
        {
          const auto panel = [&](int i) {
            return lines[paths[i]]->data() + (spin[i]*n+spins[i])*m;
          };
          gemm(true,m*m,m,m,t->data(),panel(0),n,left.data(),m);
          gemm(true,m*m,m,m,left.data(),panel(1),n,right.data(),m);
          gemm(true,m*m,m,m,right.data(),panel(2),n,out.data(),m,true);
          ++counts.first;
          ++counts.second;
          ++counts.joins;
        }
        return out;
      };
      // Reuse each two-line contraction over all networks and spin
      // assignments which need it. Its first free index is on the source.
      using Join = std::tuple<const Tensor*,Triple,const Tensor*,Triple>;
      std::map<Join,Tensor> pairs;
      std::map<Join,Complex> direct;
      std::array<Tensor,6> scratch;
      Tensor product(m*m);
      for (int id : activeTriples)
      {
        const auto& t = triples[id];
        if (method == Complete::alternatingD0 && isComplete(t)) continue;
        const auto mult = t.multiplicities();
        Triple matched{-1,-1,-1};
        int numPairs = 0, hub = none, hubSource = 3;
        Triple freeSlot{}, next{};
        std::array<Triple,3> si{}, sj{}, link{};
        for (int i = 0; i < 3; ++i)
        {
          for (int a = 0; a < 3; ++a)
          {
            link[i][a] = t.line[3*i+a];
            const int j = t.to[3*i+a]/3;
            if (mult[i][j] >= 2) matched[i] = j;
          }
          const int j = matched[i];
          if (j < 0) { hub = i; continue; }
          hubSource -= j;
          int pos = 0;
          for (int a = 0; a < 3; ++a)
          {
            const int dest = t.to[3*i+a];
            if (dest/3 == j)
            {
              si[i][pos] = a;
              sj[i][pos++] = dest%3;
            }
            else freeSlot[i] = a;
          }
          if (pos == 2)
          {
            ++numPairs;
            si[i][2] = freeSlot[i];
            sj[i][2] = 3-sj[i][0]-sj[i][1];
            const int to = t.to[3*i+freeSlot[i]]/3;
            for (int k = 0; k < 3; ++k)
              if (mult[k][to] == 2) next[i] = k;
          }
        }
        const bool complete = hub != none && numPairs == 0;
        if (complete)
          for (int i = 0; i < 3; ++i)
            for (int a = 0; a < 3; ++a)
            {
              const int j = t.to[3*i+a];
              si[i][j/3] = a;
              sj[j/3][i] = j%3;
            }
        PfaffianSum::Coefficient sum;
        for (const auto& x : baryons[t.source[0]])
          for (const auto& y : baryons[t.source[1]])
            for (const auto& z : baryons[t.source[2]])
            {
              const Component* src[] = {&x,&y,&z};
              std::array<const Tensor*,3> h{},r{};
              for (int i = 0; i < 3; ++i)
              {
                Triple spins;
                for (int a = 0; a < 3; ++a)
                {
                  const int j = t.to[3*i+a];
                  spins[a] = src[j/3]->spin[j%3];
                }
                h[i] = &dress(t.sink[i],link[i],spins);
              }
              if (complete)
              {
                std::array<const Complex*,3> a,b;
                for (int i = 0; i < 3; ++i)
                {
                  a[i] = orient(*h[i],si[i],m,scratch[i]);
                  b[i] = orient(*src[i]->tensor,sj[i],m,scratch[3+i]);
                }
                sum += pfaffian_detail::baryonTriangle(m,a,b);
                ++counts.triangles;
                continue;
              }
              Complex factor{1.};
              int first = none;
              for (int i = 0; i < 3; ++i)
              {
                const int j = matched[i];
                if (j < 0) continue;
                const auto* s = src[j]->tensor;
                const Join key{h[i],si[i],s,sj[i]};
                if (mult[i][j] == 3)
                {
                  auto [it,add] = direct.try_emplace(key);
                  if (add)
                  {
                    const auto* other = orient(*s,sj[i],m,scratch[1]);
                    it->second = std::inner_product(h[i]->begin(),h[i]->end(),other,Complex{});
                  }
                  factor *= it->second;
                }
                else
                {
                  first = i;
                  auto [it,add] = pairs.try_emplace(key);
                  if (add)
                  {
                    it->second.resize(m*m);
                    const auto* a = orient(*h[i],si[i],m,scratch[0]);
                    const auto* b = orient(*s,sj[i],m,scratch[1]);
                    gemm(true,m,m,m*m,b,a,m,it->second.data(),m);
                    ++counts.joins;
                  }
                  r[i] = &it->second;
                }
              }
              if (hub != none)
              {
                // The two double edges give effective paths between
                // the unmatched sink and source. Close the bare third
                // leg in a dot product after the two transforms.
                const int i = (hub+1)%3, j = (hub+2)%3;
                Triple axes, other;
                for (int a = 0; a < 3; ++a)
                {
                  const int to = t.to[3*hub+a];
                  if (to/3 == matched[i]) axes[0] = a;
                  else if (to/3 == matched[j]) axes[1] = a;
                  else { axes[2] = a; other[0] = to%3; }
                }
                other[1] = t.to[3*i+freeSlot[i]]%3;
                other[2] = t.to[3*j+freeSlot[j]]%3;
                const auto* s = orient(*h[hub],axes,m,scratch[0]);
                const auto* v = orient(*src[hubSource]->tensor,other,m,scratch[1]);
                gemm(true,m*m,m,m,s,r[i]->data(),m,left.data(),m);
                gemm(true,m*m,m,m,left.data(),r[j]->data(),m,right.data(),m);
                ++counts.first;
                ++counts.second;
                factor *= std::inner_product(right.begin(),right.end(),v,Complex{});
              }
              else if (numPairs == 2)
                factor *= trace(*r[first],*r[next[first]],m);
              else if (numPairs == 3)
              {
                const int j = next[first];
                gemm(false,m,m,m,r[first]->data(),r[j]->data(),m,product.data(),m);
                factor *= trace(product,*r[next[j]],m);
              }
              sum += factor;
            }
        values[id] = sum.value();
      }
      return values;
    }

    // Every non-bare path has one suffix. Visit its consumers depth first,
    // closing loops before the shared suffix buffer is reused. Only retain
    // the terminal spin blocks that can reach a baryon reduction.
    struct PathPlan
    {
      std::vector<List> children, loopsOf;
      std::vector<unsigned> mask;
      std::size_t depth = 0, blocks = 0;
    };

    PathPlan streamPlan(const std::vector<Components>& baryons, int spins) const
    {
      PathPlan plan;
      plan.children.resize(paths.size());
      plan.loopsOf.resize(paths.size());
      plan.mask.resize(paths.size());
      std::vector<std::size_t> depths(paths.size());
      for (int i : activePaths)
      {
        const auto tail = paths[i].tail;
        if (tail == none) continue;
        plan.children[tail].push_back(i);
        depths[i] = depths[tail]+1;
        plan.depth = std::max(plan.depth,depths[i]);
      }
      for (int id : activeLoops) plan.loopsOf[loops[id].second].push_back(id);
      for (const auto& [r,use] : work)
      {
        // Shared NN exchanges can also have a direct consumer. The
        // ordinary close() routine needs its entire final matrix.
        if (!use.cross.empty())
        {
          const auto full = (1u << (spins*spins))-1;
          for (auto [p,id] : use.cross) plan.mask[p] = full;
          for (auto [p,id] : use.direct) plan.mask[p] = full;
        }
        const int i = (r.k+1)%3, j = (r.k+2)%3;
        for (const auto& sink : baryons[r.sink])
          for (const auto& source : baryons[r.source])
          {
            const auto demand = [&](int path, int leg) {
              plan.mask[path] |= 1u << (sink.spin[leg]*spins+source.spin[r.dest[leg]]);
            };
            demand(r.first,i);
            demand(r.second,j);
            for (auto [p,id] : use.direct) demand(p,r.k);
          }
      }
      for (int i : activePaths)
        if (paths[i].tail != none) plan.blocks += std::popcount(plan.mask[i]);
      return plan;
    }

    // Budget dense numerical temporaries, separately from immutable provider
    // inputs, scalar results, schedule metadata and the BLAS implementation.
    // Simulate the exchange last-use order before forming meson paths.
    struct TilePlan
    {
      int width = 0, batch = 64;
      std::size_t bytes = 0, pending = 0;
    };

    TilePlan tilePlan(int m, int n, const Workspace& limit, const PathPlan* stream = nullptr) const
    {
      if (project || !activeTriples.empty() || limit.tile < 1 || limit.bytes == 0)
        throw std::invalid_argument("Bounded baryons require ordered one- or two-baryon terms and positive limits");
      const std::size_t plane = std::size_t(m)*m, square = std::size_t(n)*n;
      const auto capacity = limit.bytes/sizeof(Complex);
      const auto fail = [] {
        throw std::invalid_argument("pfaffian_baryon_mib too small for paths, live exchanges and one mode panel");
      };
      std::size_t sums = 0;
      std::set<std::tuple<char,int,int,int>> heads;
      for (int i : activePaths)
      {
        const auto& p = paths[i];
        if (p.tail == none) continue;
        heads.emplace(p.flavor,p.from,p.to,p.meson);
        ++sums;
      }
      const auto retained = stream ? stream->blocks*plane : sums*square;
      const auto peaks = heads.size() + (stream ? stream->depth : 0);
      if (retained > capacity || peaks > (capacity-retained)/square) fail();
      TilePlan plan;
      plan.bytes = (retained + peaks*square)*sizeof(Complex);
      if (work.empty()) return plan;

      List uses;
      for (const auto& p : partners) uses.push_back(p.size());
      std::set<int> live;
      for (const auto& [r,use] : work)
        for (auto [p,id] : use.cross)
        {
          live.insert(id);
          plan.pending = std::max(plan.pending,live.size());
          for (auto [other,index] : partners[id])
            if (live.contains(other))
            {
              if (id != other && --uses[other] == 0) live.erase(other);
              --uses[id];
            }
          if (!uses[id]) live.erase(id);
        }
      if (!live.empty()) throw std::logic_error("Incomplete exchange plan");

      // The shared D0 schedule replaces the ordered reduction batch with
      // a cache of unique two-edge joins. Size that cache after spin binding.
      if (limit.shareD0) return plan;

      // A reduction with only direct closures is immediately traced. Only
      // reductions used in exchanges need full spin-mode output matrices.
      if (plan.pending > (capacity-retained)/square) fail();
      const auto spare = capacity - retained - plan.pending*square;
      if (spare < 4*plane) fail();
      if (plan.pending)
      {
        plan.batch = int(std::min<std::size_t>(64,(spare-4*plane)/square));
        if (!plan.batch) fail();
      }
      std::size_t peak = 0;
      for (auto begin = work.begin(); begin != work.end(); )
      {
        const auto& first = begin->first;
        std::size_t count = 0;
        for (int i = 0; i < plan.batch && begin != work.end() &&
             first.sink == begin->first.sink && first.k == begin->first.k; ++i,++begin)
          count += !begin->second.cross.empty();
        peak = std::max(peak,count);
      }
      const auto fixed = retained + (plan.pending + peak)*square + plane;
      plan.width = int(std::min<std::size_t>(std::min(m,limit.tile),(capacity-fixed)/(3*plane)));
      if (!plan.width) fail();
      plan.bytes = std::max(plan.bytes,(fixed+3*plane*plan.width)*sizeof(Complex));
      return plan;
    }

    // Pack just A[a0:a0+w,b,q]. The source is already conjugated by
    // the provider. No alternating-tensor identity is assumed.
    static const Complex* sourcePanel(const Tensor& input, Triple axes, int m,
                                      int a0, int w, Tensor& packed)
    {
      if (axes == distinct) return input.data()+std::size_t(a0)*m*m;
      const int stride[] = {m*m,m,1};
      const int sa = stride[axes[0]], sb = stride[axes[1]], sq = stride[axes[2]];
      for (int a0local = 0; a0local < w; a0local += 8)
        for (int b0 = 0; b0 < m; b0 += 16)
          for (int q0 = 0; q0 < m; q0 += 16)
            for (int a = a0local; a < std::min(w,a0local+8); ++a)
              for (int b = b0; b < std::min(m,b0+16); ++b)
              {
                auto* dst = packed.data()+(a*m+b)*m;
                const auto* src = input.data()+(a0+a)*sa+b*sb;
                for (int q = q0; q < std::min(m,q0+16); ++q) dst[q] = src[q*sq];
              }
      return packed.data();
    }

    // In a D0 elemental all three legs use the same spatial basis. Check
    // both generating transpositions on the stored cube before identifying
    // permutations. Measure the largest defect relative to the largest entry.
    static double d0Defect(const Tensor& t, int m)
    {
      double scale = 0., error = 0.;
      const auto at = [&](int i, int j, int k) { return t[(std::size_t(i)*m+j)*m+k]; };
      for (int i = 0; i < m; ++i)
        for (int j = 0; j < m; ++j)
          for (int k = 0; k < m; ++k)
          {
            const Complex z = at(i,j,k);
            if (!std::isfinite(std::norm(z))) throw std::invalid_argument("Nonfinite D0 cube");
            scale = std::max(scale,std::norm(z));
            if (i <= j) error = std::max(error,std::norm(z+at(j,i,k)));
            if (j <= k) error = std::max(error,std::norm(z+at(i,k,j)));
          }
      return scale ? std::sqrt(error/scale) : 0.;
    }

    // Each edge specifies an ordered path and its endpoint spins. Moving
    // helicities and flavor partners can share the same spatial tensor.
    // Reordering the matched source slots contributes parity(dest). Sorting
    // the resulting edges together permutes both cubes, cancelling the signs.
    template<class Block, class Close>
    void sharedD0(const std::vector<Components>& baryons, int m, const Workspace& limit, std::size_t pending,
                  const Block& block, const Close& close, std::vector<Complex>& singles,
                  Counts& counts) const
    {
      using Edge = Triple;
      using Pair = std::array<Edge,2>;
      using Word = std::array<Edge,3>;
      struct Join
      {
        int sink;
        Pair edges;
        int source;
        auto operator<=>(const Join&) const = default;
      };
      struct Output
      {
        Tensor open;
        std::vector<std::pair<Edge,int>> traces;
      };
      std::map<const Tensor*,int> ids;
      std::vector<const Tensor*> cubes;
      std::vector<int> id(nodes.size(),none);
      for (int v : activeBaryons)
      {
        if (baryons[v].empty()) throw std::invalid_argument("No D0 spin components");
        for (const auto& c : baryons[v])
        {
          auto [it,fresh] = ids.emplace(c.tensor,int(ids.size()));
          if (fresh)
          {
            counts.d0Defect = std::max(counts.d0Defect,d0Defect(*c.tensor,m));
            if (!(counts.d0Defect <= 1.e-12))
              throw std::invalid_argument("D0 sharing requires alternating spatial cubes");
            cubes.push_back(c.tensor);
          }
          if (id[v] != none && id[v] != it->second)
            throw std::invalid_argument("D0 spin coefficients must share a spatial cube");
          id[v] = it->second;
        }
      }
      const auto visit = [&](const Reduction& r, const auto& use) {
        const int k = r.k, i = (k+1)%3, j = (k+2)%3;
        for (const auto& a : baryons[r.sink])
          for (const auto& b : baryons[r.source])
          {
            Pair p{Edge{r.first,a.spin[i],b.spin[r.dest[i]]},
                   Edge{r.second,a.spin[j],b.spin[r.dest[j]]}};
            if (p[1] < p[0]) std::swap(p[0],p[1]);
            use(Join{id[r.sink],p,id[r.source]},a.spin[k],b.spin[r.dest[k]],
                double(parity(r.dest))*a.weight*b.weight);
          }
      };

      const bool exchange = stats.exchanges != 0;
      std::map<Join,Output> jobs;
      std::vector<Complex> traces;
      struct Term { int single, trace; Complex weight; };
      std::vector<Term> terms;
      if (exchange)
      {
        // NN has only bare closing lines. Keep one mode block per distinct
        // pair and assemble the open spin matrices in the usual last-use order.
        if (counts.pathDepth) throw std::invalid_argument("D0 exchange requires bare paths");
        for (const auto& [r,use] : work)
          visit(r,[&](const Join& key,int,int,Complex){ jobs.try_emplace(key); });
      }
      else
      {
        // A complete three-line contraction can close on any edge. For
        // each pair of cubes, greedily choose the pair covering most of
        // the remaining triples, preferring shorter paths on ties.
        std::map<std::pair<int,int>,std::map<Word,int>> groups;
        for (const auto& [r,use] : work)
          visit(r,[&](const Join& key,int s,int t,Complex weight) {
            auto& group = groups[{key.sink,key.source}];
            for (auto [path,result] : use.direct)
            {
              Word word{key.edges[0],key.edges[1],Edge{path,s,t}};
              std::sort(word.begin(),word.end());
              auto [it,fresh] = group.emplace(word,int(traces.size()));
              if (fresh) traces.emplace_back();
              terms.push_back({result,it->second,weight});
            }
          });
        List length(paths.size());
        for (int p : activePaths)
          if (paths[p].tail != none) length[p] = length[paths[p].tail]+1;
        std::vector<bool> assigned(traces.size());
        for (const auto& [ends,group] : groups)
        {
          std::map<Pair,std::vector<std::pair<Edge,int>>> cover;
          std::map<int,std::set<Pair>> choices;
          for (const auto& [word,index] : group)
            for (int k = 0; k < 3; ++k)
            {
              Pair p{word[(k+1)%3],word[(k+2)%3]};
              if (p[1] < p[0]) std::swap(p[0],p[1]);
              if (choices[index].insert(p).second) cover[p].emplace_back(word[k],index);
            }
          std::map<Pair,int> demand;
          std::set<std::tuple<int,int,Pair>> order;
          const auto rank = [&](const Pair& p) {
            return std::tuple{-demand.at(p),length[p[0][0]]+length[p[1][0]],p};
          };
          for (const auto& [p,v] : cover)
          {
            demand[p] = int(v.size());
            order.insert(rank(p));
          }
          while (!order.empty())
          {
            const Pair p = std::get<2>(*order.begin());
            auto& output = jobs[{ends.first,p,ends.second}];
            for (auto [edge,index] : cover.at(p))
              if (!assigned[index])
              {
                assigned[index] = true;
                output.traces.emplace_back(edge,index);
                for (const auto& q : choices.at(index))
                {
                  order.erase(rank(q));
                  if (--demand.at(q)) order.insert(rank(q));
                }
              }
          }
        }
        if (std::find(assigned.begin(),assigned.end(),false) != assigned.end())
          throw std::logic_error("Unassigned D0 contraction");
      }

      // Count storage in mode blocks. Two panels and a closing block are
      // freed before assembling one full R and the live exchange matrices.
      const int n = 4*m;
      const std::size_t plane = std::size_t(m)*m;
      const auto capacity = limit.bytes/sizeof(Complex)/plane;
      const auto fixed = counts.pathBlocks + (exchange ? jobs.size() : 0);
      const auto live = exchange ? (pending+1)*16 : 0;
      if (capacity < fixed + std::max<std::size_t>(live,3))
        throw std::invalid_argument("pfaffian_baryon_mib too small for shared D0 contractions");
      const int width = int(std::min<std::size_t>(std::min(m,limit.tile),(capacity-fixed-1)/2));
      counts.tileWidth = width;
      const auto peak = fixed + std::max<std::size_t>(live,2*width+1);
      counts.workspaceBytes = std::max(counts.workspaceBytes,peak*plane*sizeof(Complex));
      const auto get = [&](Edge e) { return block(e[0],e[1],e[2]); };
      {
        Tensor left(width*plane), right(width*plane), temp(plane);
        for (auto begin = jobs.begin(); begin != jobs.end(); )
        {
          const int v = begin->first.sink;
          auto end = begin;
          while (end != jobs.end() && end->first.sink == v) ++end;
          for (int a = 0; a < m; a += width)
          {
            const int w = std::min(width,m-a);
            Pair prev{Edge{none,none,none},Edge{none,none,none}};
            for (auto it = begin; it != end; ++it)
            {
              auto& [key,out] = *it;
              const auto& p = key.edges;
              if (p[0] != prev[0])
              {
                const auto [x,ld] = get(p[0]);
                gemm(true,m*m,w,m,cubes[v]->data(),x+a,ld,left.data(),w);
                if (!a) ++counts.first;
              }
              if (p != prev)
              {
                const auto [y,ld] = get(p[1]);
                gemm(true,m*w,m,m,left.data(),y,ld,right.data(),m);
                if (!a) ++counts.second;
              }
              prev = p;
              if (!a) ++counts.joins;
              if (exchange && !a) out.open.resize(plane);
              auto* r = exchange ? out.open.data() : temp.data();
              gemm(false,m,m,w*m,right.data(),cubes[key.source]->data()+a*plane,m,r,m,exchange && a);
              for (auto [e,index] : out.traces)
              {
                const auto [last,ld] = get(e);
                Complex sum{};
                for (int u = 0; u < m; ++u)
                  sum = std::inner_product(r+u*m,r+(u+1)*m,last+u*ld,sum);
                traces[index] += sum;
              }
            }
          }
          begin = end;
        }
      }
      if (exchange)
      {
        Tensor matrix(std::size_t(n)*n);
        for (const auto& [r,use] : work)
        {
          std::fill(matrix.begin(),matrix.end(),Complex{});
          visit(r,[&](const Join& key,int s,int t,Complex weight) {
            const auto& open = jobs.at(key).open;
            for (int u = 0; u < m; ++u)
              for (int v = 0; v < m; ++v)
                matrix[(s*m+u)*n+t*m+v] += weight*open[u*m+v];
          });
          close(matrix,use);
        }
      }
      else
        for (const auto& term : terms) singles[term.single] += term.weight*traces[term.trace];
    }

  public:
    explicit PfaffianBaryonBatch(std::span<const PfaffianCorrelator> corrs,
                                 const CorrPfaffianHeader& h, bool projectSlots = false)
      : project(projectSlots)
    {
      if (corrs.empty()) throw std::invalid_argument("Empty baryon batch");
      Compiler compiler(*this);
      for (const auto& corr : corrs)
      {
        Compiler::Polynomial row;
        compiler.sectors.clear();
        forEachPfaffianTerm(corr,[&](const PfaffianTerm& term) { compiler.collect(term,h); });
        for (const auto& [sector,c] : compiler.sectors)
          if (c.value() != Complex{}) compiler.reduce(sector,c.value(),row);
        auto& out = rows.emplace_back();
        for (const auto& [product,sum] : row)
          if (sum.value() != Complex{}) out.emplace_back(product,sum.value());
        stats.products += out.size();
      }
      compiler.schedule();
    }

    const Stats& statistics() const { return stats; }

    // The provider may expose sparse spin tuples as a map from a spin
    // triple to a row-major dense mode tensor. Other providers supply
    // a single dense tensor over combined spin-mode indices. Returned
    // storage must stay valid and immutable for the duration of evaluate.
    template<class Data>
    std::vector<Complex> evaluate(const Times& times, Data& data, Counts* report = nullptr,
                                  Complete method = Complete::exact,
                                  const Sampling* sample = nullptr,
                                  const Workspace* limit = nullptr) const
    {
      if (sample && method != Complete::alternatingD0)
        throw std::invalid_argument("Lang sampling requires the alternating D0 plan");
      const int n = data.dimension();
      if (times.size() != 2 || n <= 0 || n > std::numeric_limits<int>::max()/n)
        throw std::invalid_argument("Invalid baryon dimension or time binding");
      constexpr bool split = requires (const Vertex& v) { data.baryonBlocks(v,0); };
      static_assert(std::is_lvalue_reference_v<decltype(data.elemental(std::declval<const Vertex&>(),0))>);
      static_assert(std::is_lvalue_reference_v<decltype(data.propagator('l',0,0))>);
      if constexpr (split)
      {
        using Blocks = decltype(data.baryonBlocks(std::declval<const Vertex&>(),0));
        static_assert(std::is_lvalue_reference_v<Blocks>);
      }
      const int spins = split ? 4 : 1, m = n/spins;
      if (n%spins) throw std::invalid_argument("Expected four spin components");
      const std::size_t square = std::size_t(n)*n, cube = std::size_t(m)*m*m;
      if (cube > std::numeric_limits<int>::max())
        throw std::invalid_argument("Baryon block exceeds integer indexing range");
      if (limit && limit->streamPaths && (project || !activeTriples.empty()))
        throw std::invalid_argument("Streamed paths require an ordered one- or two-baryon plan");
      if (limit && limit->shareD0 && (!limit->streamPaths || !split))
        throw std::invalid_argument("Shared D0 contractions require streamed paths and explicit spin blocks");
      TilePlan tile = limit && !limit->streamPaths ? tilePlan(m,n,*limit) : TilePlan{};
      const auto matrix = [&](const Tensor& t) -> const Tensor& {
        if (t.size() != square) throw std::invalid_argument("Wrong baryon line matrix shape");
        return t;
      };
      const auto meson = [&](int id) -> const Tensor& {
        const auto& v = nodes[id];
        return matrix(data.elemental(v.vertex,times[v.point]));
      };
      std::vector<Components> baryons(nodes.size());
      std::vector<std::map<Triple,Tensor>> projected(nodes.size());
      Tensor permuted;
      for (int id : activeBaryons)
      {
        const auto& [v,pt,group] = nodes[id];
        // Share a single unweighted spatial cube across spin components.
        // General dense test providers can supply their existing blocks.
        if constexpr (requires { data.factoredBaryon(v,0); })
          if (limit)
          {
            const auto& factor = data.factoredBaryon(v,times[pt]);
            if (!factor.tensor || factor.tensor->size() != cube || group != distinct)
              throw std::invalid_argument("Invalid factored baryon tensor");
            for (const auto& [spin,weight] : factor.weights)
            {
              if (std::any_of(spin.begin(),spin.end(),[&](int s){return s < 0 || s >= spins;}) ||
                  !std::isfinite(std::abs(weight)))
                throw std::invalid_argument("Invalid factored baryon spin or weight");
              baryons[id].push_back({spin,factor.tensor,weight});
            }
            continue;
          }
        const auto add = [&](Triple spin, const Tensor& t) {
          if (t.size() != cube || std::any_of(spin.begin(),spin.end(),
                         [&](int s) { return s < 0 || s >= spins; }))
            throw std::invalid_argument("Invalid baryon spin-mode block");
          if (group == distinct) { baryons[id].push_back({spin,&t}); return; }
          // Apply the same permutation to spin and mode. This is an
          // explicit sum, valid even for non-alternating input tensors.
          Triple axes = distinct;
          do
          {
            if (group[axes[0]] != group[0] || group[axes[1]] != group[1] ||
                group[axes[2]] != group[2]) continue;
            const Triple out{spin[axes[0]],spin[axes[1]],spin[axes[2]]};
            auto& dst = projected[id][out];
            dst.resize(cube);
            const auto* src = orient(t,axes,m,permuted);
            if (axes[1] == (axes[0]+1)%3)
              for (std::size_t i = 0; i < cube; ++i) dst[i] += src[i];
            else
              for (std::size_t i = 0; i < cube; ++i) dst[i] -= src[i];
          } while (std::next_permutation(axes.begin(),axes.end()));
        };
        if constexpr (split)
          for (const auto& [spin,t] : data.baryonBlocks(v,times[pt])) add(spin,t);
        else add({0,0,0},data.elemental(v,times[pt]));
        for (const auto& [spin,t] : projected[id])
          if (std::any_of(t.begin(),t.end(),[](Complex x){return x != Complex{};}))
            baryons[id].push_back({spin,&t});
      }

      Tensor{}.swap(permuted);

      const bool streamed = limit && limit->streamPaths;
      PathPlan schedule;
      if (streamed)
      {
        schedule = streamPlan(baryons,spins);
        tile = tilePlan(m,n,*limit,&schedule);
      }
      std::vector<const Tensor*> lines(paths.size());
      std::vector<Tensor> sums(paths.size());
      std::vector<Complex> closed(loops.size()), singles(singleSlots), exchanges(exchangeSlots);
      {
        std::map<std::tuple<char,int,int,int>,Tensor> heads;
        const auto build = [&](int id, const Tensor& tail, Tensor& out) {
          const auto& p = paths[id];
          auto& head = heads[{p.flavor,p.from,p.to,p.meson}];
          if (head.empty())
          {
            const auto& line = matrix(data.propagator(p.flavor,times[p.from],times[p.to]));
            const auto& v = meson(p.meson);
            if (!pfaffian_detail::spinMultiply(line,v,head,n,false))
              pfaffian_detail::multiply(line,v,head,n);
          }
          pfaffian_detail::multiply(head,tail,out,n);
        };
        for (int i : activePaths)
        {
          const auto& p = paths[i];
          if (p.tail == none)
            lines[i] = &matrix(data.propagator(p.flavor,times[p.from],times[p.to]));
          else if (!streamed)
          {
            build(i,*lines[p.tail],sums[i]);
            lines[i] = &sums[i];
          }
        }
        if (streamed)
        {
          std::vector<Tensor> scratch(schedule.depth);
          const auto visit = [&](auto&& self, int id, const Tensor& path, int depth) -> void {
            for (int loop : schedule.loopsOf[id])
              closed[loop] = trace(meson(loops[loop].first),path,n);
            if (depth && schedule.mask[id])
            {
              const unsigned mask = schedule.mask[id];
              const int blocks = std::popcount(mask);
              auto& dst = sums[id];
              if (blocks == spins*spins)
              {
                dst = path;
                lines[id] = &dst;
              }
              else
              {
                dst.resize(std::size_t(blocks)*m*m);
                auto* out = dst.data();
                for (int b = 0; b < spins*spins; ++b)
                  if (mask & (1u<<b))
                  {
                    const auto* in = path.data()+((b/spins)*n+b%spins)*m;
                    for (int u = 0; u < m; ++u)
                      out = std::copy_n(in+u*n,m,out);
                  }
              }
            }
            for (int child : schedule.children[id])
            {
              build(child,path,scratch[depth]);
              self(self,child,scratch[depth],depth+1);
            }
          };
          for (int i : activePaths)
            if (paths[i].tail == none) visit(visit,i,*lines[i],0);
        }
        else
          for (int id : activeLoops)
          {
            const auto [v,line] = loops[id];
            closed[id] = trace(meson(v),*lines[line],n);
          }
      } // Drop the heads and scratch before allocating the mode panels.

      // Bare matrices are strided by n. Packed path panels are strided by m.
      const auto spinBlock = [&](int id, int row, int col) -> std::pair<const Complex*,int> {
        if (lines[id]) return {lines[id]->data()+(row*n+col)*m,n};
        const unsigned bit = 1u << (row*spins+col);
        const unsigned mask = schedule.mask.at(id);
        if (!(mask & bit)) throw std::logic_error("Missing streamed baryon path block");
        const auto index = std::size_t(std::popcount(mask & (bit-1)));
        return {sums[id].data()+index*m*m,m};
      };

      // R[k,q] leaves the third leg open at each end. A direct
      // contraction needs only sum R[k,q] P[k,q]. For exchange keep
      // Z = transpose(R) P until the other half is ready, then tr(Z Z').
      std::map<int,Tensor> pending;
      List uses;
      for (const auto& p : partners) uses.push_back(p.size());
      Counts counts;
      counts.pathBlocks = schedule.blocks;
      counts.pathDepth = schedule.depth;
      counts.workspaceBytes = tile.bytes;
      counts.tileWidth = tile.width;
      const auto close = [&](const Tensor& r, const Closures& use) {
        for (auto [p,id] : use.direct)
          singles[id] = std::inner_product(r.begin(),r.end(),lines[p]->begin(),Complex{});
        for (auto [p,id] : use.cross)
        {
          auto& z = pending[id];
          z.resize(square);
          gemm(true,n,n,n,r.data(),lines[p]->data(),n,z.data(),n);
          counts.peakExchange = std::max(counts.peakExchange,pending.size());
          for (auto [other,index] : partners[id])
            if (auto it = pending.find(other); it != pending.end())
            {
              exchanges[index] = trace(z,it->second,n);
              if (id != other && --uses[other] == 0) pending.erase(it);
              --uses[id];
            }
          if (!uses[id]) pending.erase(id);
        }
      };

      if (limit && limit->shareD0)
        sharedD0(baryons,m,*limit,tile.pending,spinBlock,close,singles,counts);
      else
      {
        // Group requests for a fixed sink and free leg. Reuse both
        // transformed prefixes across permutations, sources and keys.
        // Chunk large groups so live rank-two outputs stay bounded.
        const auto panelSize = std::size_t(tile.width)*m*m;
        Tensor left(limit ? panelSize : (work.empty() ? 0 : cube)), right(left.size());
        Tensor sinkScratch, sourceScratch(panelSize), block(tile.width ? m*m : 0);
        for (auto begin = work.begin(); begin != work.end(); )
        {
          const auto& first = begin->first;
          const int k = first.k, i = (k+1)%3, j = (k+2)%3;
          auto end = begin;
          int total = 0;
          while (end != work.end() && end->first.sink == first.sink &&
                 end->first.k == k && total < tile.batch) { ++end; ++total; }
          std::vector<Tensor> matrices(total);
          struct Join
          {
            int index;
            Triple axes;
            int sourceSpin;
            const Tensor* source;
            Complex weight;
            const Closures* use;
          };
          using Edge = std::pair<int,int>; // path ID and destination spin
          std::map<std::pair<Edge,Edge>,std::vector<Join>> requests;
          int index = 0;
          for (auto it = begin; it != end; ++it,++index)
          {
            const auto& r = it->first;
            const int a = r.dest[i], b = r.dest[j], q = r.dest[k];
            if (!limit || !it->second.cross.empty()) matrices[index].resize(square);
            for (const auto& [spin,t,weight] : baryons[r.source])
              requests[{{r.first,spin[a]},{r.second,spin[b]}}].push_back(
                  {index,{a,b,q},spin[q],t,weight,&it->second});
          }
          for (const auto& [spin,t,weight] : baryons[first.sink])
          {
            const auto panel = [&](int slot, Edge e) {
              return lines[e.first]->data() + (spin[slot]*n + e.second)*m;
            };
            if (limit)
            {
              // Tile the contracted destination mode a. This streams the
              // matching source rows just once per join, even for permuted
              // axes. The first two products need no permuted sink cube.
              for (int a0 = 0; a0 < m; a0 += tile.width)
              {
                const int w = std::min(tile.width,m-a0);
                Edge previous{none,none};
                for (const auto& [edges,consumers] : requests)
                {
                  if (previous != edges.first)
                  {
                    const auto [base,ldx] = spinBlock(edges.first.first,spin[i],edges.first.second);
                    const auto* x = base+a0;
                    // k=2 stores [i,j,k], k=1 stores [j,k,i].
                    // For k=0 the native order [k,i,j] gives m small
                    // products with L[k,j,a] instead of L[j,k,a].
                    if (k == 0)
                      for (int u = 0; u < m; ++u)
                        gemm(true,m,w,m,t->data()+u*m*m,x,ldx,left.data()+u*m*w,w);
                    else
                      gemm(k==2,m*m,w,m,t->data(),x,ldx,left.data(),w);
                    previous = edges.first;
                    if (!a0) ++counts.first;
                  }
                  const auto [y,ldy] = spinBlock(edges.second.first,spin[j],edges.second.second);
                  if (k == 0)
                    for (int u = 0; u < m; ++u)
                      gemm(true,w,m,m,left.data()+u*m*w,y,ldy,right.data()+u*w*m,m);
                  else
                    gemm(true,m*w,m,m,left.data(),y,ldy,right.data(),m);
                  if (!a0) ++counts.second;
                  for (const auto& join : consumers)
                  {
                    const auto* a = sourcePanel(*join.source,join.axes,m,a0,w,sourceScratch);
                    gemm(false,m,m,w*m,right.data(),a,m,block.data(),m);
                    if (!a0) ++counts.joins;
                    const auto scale = weight*join.weight;
                    const int offset = (spin[k]*n+join.sourceSpin)*m;
                    auto& r = matrices[join.index];
                    if (!r.empty())
                    {
                      for (int u = 0; u < m; ++u)
                        for (int v = 0; v < m; ++v)
                          r[offset+u*n+v] += scale*block[u*m+v];
                    }
                    else
                    {
                      // Direct-only reductions have no later matrix user.
                      // Close each spin block now, including every path.
                      for (auto [p,id] : join.use->direct)
                      {
                        Complex sum{};
                        const auto [last,ld] = spinBlock(p,spin[k],join.sourceSpin);
                        for (int u = 0; u < m; ++u)
                          sum = std::inner_product(block.data()+u*m,block.data()+(u+1)*m,
                                                   last+u*ld,sum);
                        singles[id] += scale*sum;
                      }
                    }
                  }
                }
              }
              continue;
            }
            const auto* s = orient(*t,{i,j,k},m,sinkScratch);
            Edge previous{none,none};
            for (const auto& [edges,consumers] : requests)
            {
              // S[i,j,k] X[i,a] -> L[j,k,a], L[j,k,a] Y[j,b] -> H[k,a,b].
              if (previous != edges.first)
              {
                gemm(true,m*m,m,m,s,panel(i,edges.first),n,left.data(),m);
                previous = edges.first;
                ++counts.first;
              }
              gemm(true,m*m,m,m,left.data(),panel(j,edges.second),n,right.data(),m);
              ++counts.second;
              for (const auto& join : consumers)
              {
                const auto* a = orient(*join.source,join.axes,m,sourceScratch);
                auto* out = matrices[join.index].data() + (spin[k]*n+join.sourceSpin)*m;
                gemm(false,m,m,m*m,right.data(),a,m,out,n,true);
                ++counts.joins;
              }
            }
          }
          index = 0;
          for (auto it = begin; it != end; ++it,++index)
            if (!matrices[index].empty()) close(matrices[index],it->second);
          begin = end;
        }
      }
      if (limit && counts.peakExchange != tile.pending)
        throw std::logic_error("Incorrect bounded exchange plan");
      if (!pending.empty()) throw std::logic_error("Incomplete baryon exchange schedule");
      const auto three = evaluateThree(baryons,lines,m,n,counts,method);
      const Complex extra = method == Complete::alternatingD0
                          ? alternatingTotal(baryons,lines,m,n,counts,sample) : Complex{};
      std::vector<Complex> result;
      for (const auto& row : rows)
      {
        PfaffianSum::Coefficient sum;
        for (const auto& [p,weight] : row)
        {
          Complex value = p.triple != none ? three[p.triple] :
                          p.exchange == none ? singles[p.single] : exchanges[p.exchange];
          if (p.other != none) value *= singles[p.other];
          for (int id : p.loops) value *= closed[id];
          sum += weight*value;
        }
        if (sample) counts.estimate.other = sum.value();
        result.push_back(sum.value()+extra);
      }
      if (report) *report = counts;
      return result;
    }
  };
}
