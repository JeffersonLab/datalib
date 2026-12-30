#pragma once
#include <datalib/superb/pfaffian_baryon_square.h>
#include <random>
#include <numeric>
#include <cstdint>

namespace Hadron::pfaffian_detail::baryon_lang
{
  namespace sq = baryon_square;
  using sq::Z;
  using sq::detail::Data;
  using sq::detail::multiply;

  struct Local
  {
    Data sink, source;
    std::array<Data,4> prop;

    sq::Blocks blocks() const
    {
      return {prop[0].data(),prop[1].data(),prop[2].data(),prop[3].data()};
    }

    // The basis columns are W = V U. Transform the sink with U on
    // each leg, the prepared source with conj(U), and P with U^dag P U.
    Local(int n, const Z* s, const Z* t, const sq::Blocks& p,
          const Data& left, const Data& right)
    {
      if (n <= 0 || n > std::numeric_limits<int>::max()/n/n ||
          left.size()!=std::size_t(n)*n || right.size()!=left.size())
        throw std::invalid_argument("Wrong Lang basis dimensions");
      const int m = n*n;
      Data tmp(m);
      const auto conjugate = [&](const Data& u) {
        Data v(m);
        for (int i = 0; i < m; ++i) v[i] = std::conj(u[i]);
        multiply(true,false,n,n,n,v.data(),u.data(),tmp.data());
        for (int i = 0; i < m; ++i)
          if (!(std::abs(tmp[i]-double(i/n==i%n)) < 1.e-11))
            throw std::invalid_argument("Nonunitary Lang basis");
        return v;
      };
      const auto a = conjugate(left), b = conjugate(right);
      auto rotate = [&](const Z* x,const Data& u,Data& y) {
        auto v = sq::detail::transform(n,x,u.data(),u.data(),true);
        y.resize(v.size());
        multiply(false,false,m,n,n,v.data(),u.data(),y.data());
      };
      rotate(s,left,sink);
      rotate(t,b,source);
      for (int i = 0; i < 4; ++i)
      {
        prop[i].resize(m);
        multiply(true,false,n,n,n,a.data(),p[i],tmp.data());
        multiply(false,false,n,n,n,tmp.data(),right.data(),prop[i].data());
      }
    }
  };

  struct Request
  {
    int draws;
    std::uint64_t seed;
    Data sink, source;
    bool propagated = false;
  };

  struct Estimate
  {
    Z value{}, other{};
    double standardError = 0.;
    std::vector<double> probability;
    std::vector<int> multiplicity;
    Data contribution;
  };

  // Source-only sampling marginalizes two legs of a triple drawn
  // proportionally to |Bt|. An experimental alternative uses a proxy
  // for the three propagated sink baryons. Neither changes the spin
  // polynomial or any value at a selected mode.
  inline std::vector<double> probabilities(int n, const Local& local, bool propagated)
  {
    std::vector<double> p(n);
    if (propagated)
    {
      // For the proposal only, average the two diagonal spin blocks.
      // Transport a sink tensor into the source space on all its legs.
      Data a(n*n), v(local.sink.size());
      for (int i = 0; i < n*n; ++i) a[i] = (local.prop[0][i]+local.prop[3][i])/2.;
      const auto tmp = sq::detail::transform(n,local.sink.data(),a.data(),a.data(),true);
      multiply(false,false,n*n,n,n,tmp.data(),a.data(),v.data());
      for (std::size_t i = 0; i < v.size(); ++i) p[i%n] += std::norm(v[i]);
      const double scale = *std::max_element(p.begin(),p.end());
      if (!(scale > 0.) || !std::isfinite(scale))
        throw std::invalid_argument("Null or nonfinite propagated Lang weights");
      for (auto& x : p)
      {
        const double y = x/scale;
        x = y*y*y;
      }
    }
    else
      for (std::size_t i = 0; i < local.source.size(); ++i)
        p[i%n] += std::abs(local.source[i]);
    const double total = std::accumulate(p.begin(),p.end(),0.);
    if (!(total > 0.) || !std::isfinite(total))
      throw std::invalid_argument("Null or nonfinite Lang source");
    // Keep full support even when localization underflows.
    for (auto& x : p) x = 0.99*x/total + 0.01/n;
    return p;
  }

  inline Estimate estimate(int n, const Z* sink, const Z* source,
                           const sq::Blocks& p, const sq::Poly& poly,
                           Z common, const Request& r)
  {
    if (r.draws < 2)
      throw std::invalid_argument("Lang error estimation requires at least two draws");
    const Local localized(n,sink,source,p,r.sink,r.source);
    Estimate out;
    out.probability = probabilities(n,localized,r.propagated);
    out.multiplicity.resize(n);
    out.contribution.resize(n);
    std::mt19937_64 generator(r.seed);
    std::discrete_distribution<int> pick(out.probability.begin(),out.probability.end());
    out.probability = pick.probabilities();
    for (int d = 0; d < r.draws; ++d) ++out.multiplicity[pick(generator)];

    sq::detail::Columns selected;
    for (int l = 0; l < n; ++l)
      if (out.multiplicity[l]) selected.index.push_back(l);
    const auto blocks = localized.blocks();
    sq::detail::Evaluator work(n,localized.sink.data(),localized.source.data(),blocks,&selected);
    for (const auto& [key,terms] : sq::detail::makePlan(poly))
      work.contract(key,terms,false);

    // Each X_l contains the sum over all seven squares, including signs.
    // The same draw is used in every term of that sum. Compute the
    // complex mean-square error from whole draws, including duplicates.
    for (std::size_t i = 0; i < selected.index.size(); ++i)
    {
      const int l = selected.index[i];
      out.contribution[l] = common * selected.values[i];
      out.value += double(out.multiplicity[l])*out.contribution[l]/out.probability[l];
    }
    out.value /= double(r.draws);
    double scatter = 0.;
    for (int l : selected.index)
      scatter += out.multiplicity[l]*std::norm(out.contribution[l]/out.probability[l]-out.value);
    out.standardError = std::sqrt(scatter/(double(r.draws)*(r.draws-1)));
    return out;
  }
}
