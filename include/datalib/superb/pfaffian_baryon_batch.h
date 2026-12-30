#pragma once

#include <datalib/superb/pfaffian_sum.h>
#include <compare>
#include <numeric>
#include <span>
#include <tuple>
#include <type_traits>

namespace Hadron
{
  // Batch of smeared two-point functions. A term contains one baryon
  // on each side with up to four mesons, or two on each side with no
  // mesons. Each baryon is an ordered three-index tensor. In particular
  // no antisymmetry of its numerical entries is assumed.
  class PfaffianBaryonBatch
  {
    using Complex = std::complex<double>;
    using Tensor = PfaffianBlocks::Tensor;
    using Times = Datalib::Model::Array1dO<int>;
    using Vertex = HadronDispVertex_t;
    using Triple = std::array<int,3>;
    using List = std::vector<int>;
    static constexpr int none = -1;
    static constexpr int maxLines = 7;

  public:
    struct Stats
    {
      std::size_t layouts = 0, subsets = 0, pairings = 0, products = 0;
      std::size_t paths = 0, loops = 0, singles = 0, exchanges = 0, reductions = 0;
    };
    struct Counts
    {
      std::size_t first = 0, second = 0, joins = 0, peakExchange = 0;
    };

  private:
    Stats stats;
    struct Node
    {
      Vertex vertex;
      int point;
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

    struct Product
    {
      int single = none, other = none, exchange = none;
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

      int node(const Vertex& v, int point)
      {
        for (int i = 0; i < int(plan.nodes.size()); ++i)
          if (plan.nodes[i].point == point && plan.nodes[i].vertex == v) return i;
        plan.nodes.push_back({v,point});
        return int(plan.nodes.size())-1;
      }

      int path(const Path& key)
      {
        auto [it,added] = pathIds.try_emplace(key,pathIds.size());
        if (added) plan.paths.push_back(key);
        return it->second;
      }

      using Polynomial = std::map<Product,PfaffianSum::Coefficient>;
      void collect(const PfaffianTerm& term, const CorrPfaffianHeader& h, Polynomial& row)
      {
        const auto& w = term.word;
        const auto& pairing = term.pairing;
        List sink, source, mesons, q, bar, qm, bm;
        for (const auto& [id,entry] : w.vertices)
        {
          const auto& [v,point] = entry;
          if (!v.smearedP || (point != 1 && point != 2) ||
              (v.type != 'M' && v.type != 'B'))
            throw std::invalid_argument("Expected smeared two-point baryons and mesons");
          const int vertex = node(v,point);
          const auto slots = pfaffian_detail::fieldSlots(w,id,v.type == 'B' ? 3 : 2);
          if (v.type == 'M')
          {
            mesons.push_back(vertex);
            bm.push_back(slots[0]);
            qm.push_back(slots[1]);
          }
          else
          {
            if (v.creation_op != (point == 2))
              throw std::invalid_argument("Expected baryons at sink and antibaryons at source");
            (v.creation_op ? source : sink).push_back(vertex);
            auto& ids = v.creation_op ? bar : q;
            ids.insert(ids.end(),slots.begin(),slots.end());
          }
        }
        if (sink.size() != source.size() ||
            !((sink.size() == 1 && mesons.size() <= 4) ||
              (sink.size() == 2 && mesons.empty())))
          throw std::invalid_argument("Expected one baryon pair with up to four mesons or two bare pairs");
        if (!pairing.sign) return;
        const int offset = q.size();
        q.insert(q.end(),qm.begin(),qm.end());
        bar.insert(bar.end(),bm.begin(),bm.end());
        int sign = pairing.sign;
        const auto r = pfaffian_detail::order(q,pairing.rows,sign);
        const auto c = pfaffian_detail::order(bar,pairing.columns,sign);
        Masks masks{};
        std::array<char,maxLines> flavor{};
        const int n = q.size();
        for (int i = 0; i < n; ++i)
        {
          const auto& allowed = pairing.allowed_columns.at(r[i]);
          for (int j = 0; j < n; ++j)
            if (std::binary_search(allowed.begin(),allowed.end(),c[j])) masks[i] |= 1u<<j;
          flavor[i] = pfaffian_detail::lineFlavor(w.prod[q[i]].flavor,h);
        }
        for (const auto& perm : expand(masks,n))
        {
          ++plan.stats.pairings;
          Product product;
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
          row[product] += double(sign*perm.sign) * term.weight;
        }
      }

      void schedule()
      {
        // Omit attachments cancelled in every output row. Direct terms
        // can choose any free axis. Prefer a pair already needed by
        // exchange, then the most frequent pair across all source keys.
        std::vector<bool> single(singleIds.size()), exchange(exchangeIds.size());
        std::vector<bool> loop(plan.loops.size()), line(plan.paths.size()), baryon(plan.nodes.size());
        for (const auto& row : plan.rows)
          for (const auto& [p,w] : row)
          {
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

    struct Component { Triple spin; const Tensor* tensor; };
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

  public:
    explicit PfaffianBaryonBatch(std::span<const PfaffianCorrelator> corrs,
                                 const CorrPfaffianHeader& h)
    {
      if (corrs.empty()) throw std::invalid_argument("Empty baryon batch");
      Compiler compiler(*this);
      for (const auto& corr : corrs)
      {
        Compiler::Polynomial row;
        forEachPfaffianTerm(corr,[&](const PfaffianTerm& term) { compiler.collect(term,h,row); });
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
    std::vector<Complex> evaluate(const Times& times, Data& data, Counts* report = nullptr) const
    {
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
      const auto matrix = [&](const Tensor& t) -> const Tensor& {
        if (t.size() != square) throw std::invalid_argument("Wrong baryon line matrix shape");
        return t;
      };
      const auto meson = [&](int id) -> const Tensor& {
        const auto& v = nodes[id];
        return matrix(data.elemental(v.vertex,times[v.point]));
      };
      std::vector<Components> baryons(nodes.size());
      for (int id : activeBaryons)
      {
        const auto& [v,pt] = nodes[id];
        const auto add = [&](Triple spin, const Tensor& t) {
          if (t.size() != cube || std::any_of(spin.begin(),spin.end(),
                         [&](int s) { return s < 0 || s >= spins; }))
            throw std::invalid_argument("Invalid baryon spin-mode block");
          baryons[id].push_back({spin,&t});
        };
        if constexpr (split)
          for (const auto& [spin,t] : data.baryonBlocks(v,times[pt])) add(spin,t);
        else add({0,0,0},data.elemental(v,times[pt]));
      }

      // Suffixes precede their consumers. Each P M product is also
      // shared across distinct suffixes. Bare lines stay in the provider.
      std::vector<const Tensor*> lines(paths.size());
      std::vector<Tensor> sums(paths.size());
      std::map<std::tuple<char,int,int,int>,Tensor> heads;
      for (int i : activePaths)
      {
        const auto& p = paths[i];
        const auto& line = matrix(data.propagator(p.flavor,times[p.from],times[p.to]));
        if (p.tail == none) { lines[i] = &line; continue; }
        auto& head = heads[{p.flavor,p.from,p.to,p.meson}];
        if (head.empty())
        {
          const auto& v = meson(p.meson);
          if (!pfaffian_detail::spinMultiply(line,v,head,n,false))
            pfaffian_detail::multiply(line,v,head,n);
        }
        pfaffian_detail::multiply(head,*lines[p.tail],sums[i],n);
        lines[i] = &sums[i];
      }
      heads.clear();
      std::vector<Complex> closed(loops.size()), singles(singleSlots), exchanges(exchangeSlots);
      for (int id : activeLoops)
      {
        const auto [v,line] = loops[id];
        closed[id] = trace(meson(v),*lines[line],n);
      }

      // R[k,q] leaves the third leg open at each end. A direct
      // contraction needs only sum R[k,q] P[k,q]. For exchange keep
      // Z = transpose(R) P until the other half is ready, then tr(Z Z').
      std::map<int,Tensor> pending;
      List uses;
      for (const auto& p : partners) uses.push_back(p.size());
      Counts counts;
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

      // Group requests for a fixed sink and free leg. Reuse both
      // transformed prefixes across permutations, sources and keys.
      // Chunk large groups so live rank-two outputs stay bounded.
      Tensor left(work.empty() ? 0 : cube), right(left.size()), sinkScratch, sourceScratch;
      for (auto begin = work.begin(); begin != work.end(); )
      {
        const auto& first = begin->first;
        const int k = first.k, i = (k+1)%3, j = (k+2)%3;
        auto end = begin;
        int total = 0;
        while (end != work.end() && end->first.sink == first.sink &&
               end->first.k == k && total < 64) { ++end; ++total; }
        std::vector<Tensor> matrices(total,Tensor(square));
        struct Join { int index; Triple axes; int sourceSpin; const Tensor* source; };
        using Edge = std::pair<int,int>; // path ID and destination spin
        std::map<std::pair<Edge,Edge>,std::vector<Join>> requests;
        int index = 0;
        for (auto it = begin; it != end; ++it,++index)
        {
          const auto& r = it->first;
          const int a = r.dest[i], b = r.dest[j], q = r.dest[k];
          for (const auto& [spin,t] : baryons[r.source])
            requests[{{r.first,spin[a]},{r.second,spin[b]}}].push_back(
                {index,{a,b,q},spin[q],t});
        }
        for (const auto& [spin,t] : baryons[first.sink])
        {
          const auto* s = orient(*t,{i,j,k},m,sinkScratch);
          const auto panel = [&](int slot, Edge e) {
            return lines[e.first]->data() + (spin[slot]*n + e.second)*m;
          };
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
        for (auto it = begin; it != end; ++it) close(matrices[index++],it->second);
        begin = end;
      }
      if (!pending.empty()) throw std::logic_error("Incomplete baryon exchange schedule");
      std::vector<Complex> result;
      for (const auto& row : rows)
      {
        PfaffianSum::Coefficient sum;
        for (const auto& [p,weight] : row)
        {
          Complex value = p.exchange == none ? singles[p.single] : exchanges[p.exchange];
          if (p.other != none) value *= singles[p.other];
          for (int id : p.loops) value *= closed[id];
          sum += weight*value;
        }
        result.push_back(sum.value());
      }
      if (report) *report = counts;
      return result;
    }
  };
}
