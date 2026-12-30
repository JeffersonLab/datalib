#pragma once

#ifdef SUPERBBLAS_USE_CBLAS
#  ifdef SUPERBBLAS_USE_MKL
#    include <mkl.h>
#  else
#    include <superbblas/cblas.h>
#  endif
#endif
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstddef>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>

namespace Hadron::pfaffian_detail::baryon_square
{
  using Z = std::complex<double>;
  using Word = std::array<int,9>;
  using Poly = std::map<Word,Z>;
  using Blocks = std::array<const Z*,4>;

  namespace detail
  {
    // For a sink-by-source array of perambulator labels
    //
    //     a b f
    //     c d g
    //     h m e
    //
    // contract the square abcd once. All five remaining edges touch
    // the last sink or source. Group their contractions first by fg.
    using Square = std::array<int,4>;
    using Closing = std::array<int,5>;
    using Group = std::pair<Square,int>;
    using Terms = std::map<Closing,Z>;
    using Plan = std::map<Square,Terms>;
    using Data = std::vector<Z>;

    template<class Visit>
    inline void placements(const Word& w, Visit visit)
    {
      // Even permutations precede odd ones. A row permutation acts on
      // the three source tensors' slots and a column permutation on the
      // three sink tensors' slots. Each sign therefore occurs three times.
      constexpr int order[6][3] = {{0,1,2},{1,2,0},{2,0,1},{0,2,1},{2,1,0},{1,0,2}};
      for (int i = 0; i < 6; ++i)
        for (int j = 0; j < 6; ++j)
        {
          Word v;
          for (int a = 0; a < 3; ++a)
            for (int b = 0; b < 3; ++b)
              v[3*a+b] = w[3*order[i][a]+order[j][b]];
          const Square square{v[0],v[1],v[3],v[4]};
          const Closing closing{v[2],v[5],v[6],v[7],v[8]};
          visit(Group{square,4*v[2]+v[5]},closing,(i < 3) == (j < 3) ? 1. : -1.);
        }
    }

    template<class Key>
    using Candidates = std::map<Key,std::vector<std::size_t>>;

    // A word can have several orientations yielding the same key. Count
    // it only once. The caller visits word indices in increasing order.
    inline void addWord(std::vector<std::size_t>& indices, std::size_t i)
    {
      if (indices.empty() || indices.back() != i) indices.push_back(i);
    }

    // Assign each word to a key, taking the most widely shared remaining
    // key at each step. Ordered maps give deterministic tie breaking.
    template<class Key>
    inline std::vector<Key> cover(Candidates<Key> candidates, std::size_t count)
    {
      std::vector<Key> assignment(count);
      std::vector<bool> taken(count,false);
      while (count)
      {
        const auto best = std::max_element(candidates.begin(),candidates.end(),
          [](const auto& a, const auto& b) { return a.second.size() < b.second.size(); });
        if (best == candidates.end() || best->second.empty())
          throw std::logic_error("Incomplete baryon square cover");
        for (auto i : best->second)
        {
          assignment[i] = best->first;
          taken[i] = true;
          --count;
        }
        candidates.erase(best);
        for (auto& item : candidates)
        {
          auto& indices = item.second;
          indices.erase(std::remove_if(indices.begin(),indices.end(),
            [&](std::size_t i) { return taken[i]; }),indices.end());
        }
      }
      return assignment;
    }

    inline bool finite(Z value)
    {
      return std::isfinite(value.real()) && std::isfinite(value.imag());
    }

    inline Plan makePlan(const Poly& input)
    {
      std::vector<std::pair<Word,Z>> terms;
      Candidates<Square> squares;
      for (const auto& [word,weight] : input)
      {
        for (int spin : word)
          if (spin < 0 || spin > 3) throw std::invalid_argument("Invalid baryon square spin label");
        if (!finite(weight)) throw std::invalid_argument("Nonfinite baryon square coefficient");
        if (weight == Z{}) continue;
        const auto i = terms.size();
        terms.emplace_back(word,weight);
        placements(word,[&](const Group& g, const Closing&, double) {
          addWord(squares[g.first],i);
        });
      }
      const auto first = cover(std::move(squares),terms.size());
      const std::set<Square> selected(first.begin(),first.end());

      // Once the N^6 products are selected, use any of the selected
      // squares for each word to share the N^5 closing products.
      Candidates<Group> groups;
      for (std::size_t i = 0; i < terms.size(); ++i)
        placements(terms[i].first,[&](const Group& g, const Closing&, double) {
          if (selected.count(g.first)) addWord(groups[g],i);
        });
      const auto chosen = cover(std::move(groups),terms.size());
      Plan result;
      for (std::size_t i = 0; i < terms.size(); ++i)
      {
        bool assigned = false;
        placements(terms[i].first,[&](const Group& g, const Closing& closing, double sign) {
          if (assigned || g != chosen[i]) return;
          auto& weight = result[g.first][closing];
          weight += sign*terms[i].second;
          if (!finite(weight)) throw std::overflow_error("Baryon square coefficient overflow");
          assigned = true;
        });
        if (!assigned) throw std::logic_error("Missing baryon square orientation");
      }
      return result;
    }

    // All products are bilinear and row-major. A may be a column slice
    // of a wider matrix. Only the second and later tiles accumulate.
    inline void multiply(bool transposeA, bool transposeB, int rows, int cols, int inner,
                         const Z* a, const Z* b, Z* output,
                         int leadingA = 0, bool accumulate = false)
    {
      const int stride = leadingA ? leadingA : (transposeA ? rows : inner);
#ifdef SUPERBBLAS_USE_CBLAS
      const Z one{1.}, beta{accumulate ? 1. : 0.};
      cblas_zgemm(CblasRowMajor,transposeA ? CblasTrans : CblasNoTrans,
                  transposeB ? CblasTrans : CblasNoTrans,rows,cols,inner,
                  &one,a,stride,b,transposeB ? inner : cols,
                  &beta,output,cols);
#else
      for (int i = 0; i < rows; ++i)
        for (int j = 0; j < cols; ++j)
        {
          Z value{};
          for (int k = 0; k < inner; ++k)
          {
            const auto left = transposeA ? std::size_t(k)*stride+i : std::size_t(i)*stride+k;
            const auto right = transposeB ? std::size_t(j)*inner+k : std::size_t(k)*cols+j;
            value += a[left]*b[right];
          }
          auto& entry = output[std::size_t(i)*cols+j];
          if (accumulate) entry += value;
          else entry = value;
        }
#endif
    }

    // Transform slots zero and one, leaving the third slot free.
    // V_ab[y,z,i] = sum_xu Bs[x,u,i] P_a[x,y] P_b[u,z] at the sink.
    // U_fg[i,j,w] = sum_xu Bt[x,u,w] P_f[i,x] P_g[j,u] at the source.
    inline Data transform(int n, const Z* tensor, const Z* p, const Z* q, bool sink)
    {
      const int width = n*n;
      Data temp(std::size_t(width)*n), result(temp.size());
      multiply(sink,false,n,width,n,p,tensor,temp.data());
      for (int i = 0; i < n; ++i)
        multiply(sink,false,n,n,n,q,temp.data()+i*width,result.data()+i*width);
      return result;
    }

    inline Data reverseAxes(int n, const Z* a)
    {
      Data result(std::size_t(n)*n*n);
      for (int i = 0; i < n; ++i)
        for (int z = 0; z < n; ++z)
          for (int y = 0; y < n; ++y)
            result[(i*n+z)*n+y] = a[(y*n+z)*n+i];
      return result;
    }

    // The outer l tile shares its right panel across every i tile. Form
    // panels two rows at a time to avoid a second panel-sized buffer.
    inline constexpr int tileI = 8, tileL = 16, panelRows = 2;

    inline void panel(int n, int begin, int count, const Data& a, const Data& b,
                      Data& scratch, Data& output)
    {
      const int width = n*n;
      for (int first = 0; first < count; first += panelRows)
      {
        const int run = std::min(panelRows,count-first);
        multiply(false,true,run*n,width,n,a.data()+std::size_t(begin+first)*width,
                 b.data(),scratch.data());
        // [i,z,k,t] -> [i,k,z,t]
        for (int i = 0; i < run; ++i)
          for (int z = 0; z < n; ++z)
            for (int k = 0; k < n; ++k)
              std::copy_n(scratch.data()+std::size_t(i*n+z)*width+k*n,n,
                          output.data()+std::size_t((first+i)*n+k)*width+z*n);
      }
    }

    // Retain the outermost source index l for a conditional sum. This
    // indexes actual modes. A repeated draw never duplicates a panel.
    struct Columns
    {
      std::vector<int> index;
      Data values;
    };

    class Evaluator
    {
      const int n, width, ni, nl;
      const Z* sink;
      const Z* source;
      const Blocks& blocks;
      Data left, right, product, permuted, reversedSource;
      std::array<Data,16> sinkCache;
      Columns* selected;
      Data rightSource;

      const Data& sinkTransform(int a, int b)
      {
        auto& item = sinkCache[4*a+b];
        if (item.empty()) item = transform(n,sink,blocks[a],blocks[b],true);
        return item;
      }

      // Pack U[(fg,w),ij] once for this square. Each i tile reads
      // a contiguous range of columns from every row.
      Data packSource(const std::array<int,16>& groups, int count) const
      {
        Data packed(std::size_t(count)*n*width);
        for (int fg = 0; fg < 16; ++fg)
        {
          const int group = groups[fg];
          if (group < 0) continue;
          const auto u = transform(n,source,blocks[fg/4],blocks[fg%4],false);
          for (int w = 0; w < n; ++w)
            for (int ij = 0; ij < width; ++ij)
              packed[(std::size_t(group)*n+w)*width+ij] = u[ij*n+w];
        }
        return packed;
      }

    public:
      Evaluator(int modes, const Z* bs, const Z* bt, const Blocks& p,
                Columns* columns = nullptr)
        : n(modes), width(n*n), ni(std::min(n,columns ? 4 : tileI)),
          nl(columns ? std::min(8,int(columns->index.size())) : std::min(n,tileL)),
          sink(bs), source(bt), blocks(p),
          left(std::size_t(ni)*n*width), right(std::size_t(nl)*n*width),
          product(std::max(std::size_t(ni)*nl*width,std::size_t(panelRows)*n*width)),
          permuted(std::size_t(ni)*nl*width), reversedSource(reverseAxes(n,source)),
          selected(columns)
      {
        if (!selected) return;
        if (nl < 1 || selected->index.size() > std::size_t(n))
          throw std::invalid_argument("Invalid number of selected K3,3 columns");
        selected->values.assign(selected->index.size(),{});
        rightSource.resize(selected->index.size()*width);
        int prev = -1;
        for (std::size_t i = 0; i < selected->index.size(); ++i)
        {
          const int l = selected->index[i];
          if (l <= prev || l >= n)
            throw std::invalid_argument("Expected increasing source mode indices");
          std::copy_n(reversedSource.data()+l*width,width,rightSource.data()+i*width);
          prev = l;
        }
      }

      Z contract(const Square& key, const Terms& terms, bool verbose)
      {
        using Clock = std::chrono::steady_clock;
        const auto seconds = [](auto t, auto u) { return std::chrono::duration<double>(u-t).count(); };
        const auto start = Clock::now();
        const auto [a,b,c,d] = key;
        if (verbose)
          std::cerr << "K33 start " << a << b << c << d << " terms " << terms.size()
                    << " tiles " << ni << "x" << nl << std::endl;

        const auto vab = reverseAxes(n,sinkTransform(a,b).data());
        const auto vdc = reverseAxes(n,sinkTransform(d,c).data());
        std::array<int,16> groups;
        groups.fill(-1);
        int count = 0;
        for (const auto& term : terms)
        {
          auto& group = groups[4*term.first[0]+term.first[1]];
          if (group < 0) group = count++;
        }
        const auto packed = packSource(groups,count);
        Data partial(std::size_t(count)*nl*width), vtile(std::size_t(nl)*width), small(width);
        double panels = seconds(start,Clock::now()), gemm = 0.;
        Z sum{};
        const int columns = selected ? int(selected->index.size()) : n;
        for (int l0 = 0; l0 < columns; l0 += nl)
        {
          const int q = std::min(nl,columns-l0);
          const auto rightStart = Clock::now();
          // R[lj,zt] = sum_u Bt[u,z,l] V_dc[u,t,j]
          // Reversing the first two slots of both the lower sink and
          // the right source contributes two cancelling signs.
          panel(n,l0,q,selected ? rightSource : reversedSource,vdc,product,right);
          panels += seconds(rightStart,Clock::now());
          for (int i0 = 0; i0 < n; i0 += ni)
          {
            const int r = std::min(ni,n-i0);
            const auto leftStart = Clock::now();
            // L[ik,zt] = sum_y V_ab[y,z,i] Bt[y,t,k]
            panel(n,i0,r,vab,reversedSource,product,left);
            const auto formed = Clock::now();
            panels += seconds(leftStart,formed);
            multiply(false,true,r*n,q*n,width,left.data(),right.data(),product.data());
            gemm += seconds(formed,Clock::now());

            // Q[ik,lj] -> [kl,ij], with local i and l coordinates.
            for (int i = 0; i < r; ++i)
              for (int kl = 0; kl < n*q; ++kl)
                std::copy_n(product.data()+(std::size_t(i)*n*q+kl)*n,n,
                            permuted.data()+(std::size_t(kl)*r+i)*n);

            // S[(fg,w),kl] += sum_ij U[(fg,w),ij] Q[kl,ij].
            // Reset on the first i tile, including a short final l tile.
            multiply(false,true,count*n,n*q,r*n,packed.data()+i0*n,permuted.data(),
                     partial.data(),width,i0 != 0);
          }

          // Finish the l tile immediately. No accumulated n^4 tensor
          // survives an i tile or a complete contraction.
          for (const auto& [closing,weight] : terms)
          {
            const auto [f,g,h,m,e] = closing;
            const auto& v = sinkTransform(h,m);
            const auto offset = std::size_t(groups[4*f+g])*n*n*q;
            if (selected)
            {
              // Contract each retained l separately for its sampling
              // weight and variance. The left panel is now free.
              for (int col = 0; col < q; ++col)
              {
                const int l = selected->index[l0+col];
                for (int k = 0; k < n; ++k)
                {
                  std::copy_n(v.data()+(std::size_t(k)*n+l)*n,n,vtile.data()+k*n);
                  for (int w = 0; w < n; ++w)
                    left[w*n+k] = partial[offset+(w*n+k)*q+col];
                }
                multiply(false,false,n,n,n,left.data(),vtile.data(),small.data());
                Z value{};
                for (int w = 0; w < n; ++w)
                  for (int y = 0; y < n; ++y)
                    value += small[w*n+y]*blocks[e][y*n+w];
                selected->values[l0+col] += weight*value;
              }
              continue;
            }
            for (int k = 0; k < n; ++k)
              std::copy_n(v.data()+(std::size_t(k)*n+l0)*n,q*n,
                          vtile.data()+std::size_t(k)*q*n);
            multiply(false,false,n,n,n*q,partial.data()+offset,vtile.data(),small.data());
            Z value{};
            for (int w = 0; w < n; ++w)
              for (int y = 0; y < n; ++y)
                value += small[w*n+y]*blocks[e][y*n+w];
            sum += weight*value;
          }
          if (verbose)
            std::cerr << "K33 tile " << a << b << c << d << " l_end " << l0+q << "/" << n
                      << " elapsed_s " << seconds(start,Clock::now()) << std::endl;
        }
        if (verbose)
          std::cerr << "K33 square " << a << b << c << d << " terms " << terms.size()
                    << " closures " << count << " panel_s " << panels << " gemm_s " << gemm
                    << " close_s " << seconds(start,Clock::now())-panels-gemm
                    << " sum " << sum << std::endl;
        return sum;
      }
    };
  }

  // Contract a K3,3 polynomial with one identical, fully alternating mode
  // tensor at all three sinks and another at all three sources. The caller
  // supplies all phases and conjugations. Each tensor has n^3 entries with
  // the last slot varying fastest. Word[3*r+c] selects the n x n row-major
  // perambulator blocks[2*sink_spin+source_spin] for sink r and source c.
  //
  // Tiling the two outer indices bounds scratch storage by O(n^3).
  // Each square takes one n^6 product in tiles, plus n^5 contractions
  // for the right panel, each pass over the left panel and each fg group.
  inline Z evaluate(int n, const Z* sink, const Z* source, const Blocks& blocks,
                    const Poly& polynomial, bool verbose = false)
  {
    if (n <= 0 || n > std::numeric_limits<int>::max()/n/n)
      throw std::invalid_argument("Invalid baryon square mode count");
    if (!sink || !source || std::find(blocks.begin(),blocks.end(),nullptr) != blocks.end())
      throw std::invalid_argument("Missing baryon square tensor or perambulator block");
    const auto width = std::size_t(n)*n;
    const auto limit = detail::Data{}.max_size();
    if (width > limit/16/n)
      throw std::length_error("Baryon square workspace size overflow");

    const auto plan = detail::makePlan(polynomial);
    if (verbose)
      std::cerr << "K33 terms " << polynomial.size() << " squares " << plan.size() << std::endl;
    if (plan.empty()) return {};
    detail::Evaluator work(n,sink,source,blocks);
    Z sum{};
    for (const auto& [key,terms] : plan) sum += work.contract(key,terms,verbose);
    return sum;
  }
}
