#pragma once
#include <datalib/superb/pfaffian_baryon_square.h>
#include <random>
#include <numeric>
#include <cstdint>
#include <chrono>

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
    int exactModes = 0, strata = 0;
    int pilotModes = 0;
    bool pilotControl = false;
    int intermediateModes = 0, intermediateDraws = 0;

    void validate(int n) const
    {
      if (draws < 2)
        throw std::invalid_argument("Lang error estimation requires at least two draws");
      if (pilotModes && (!propagated || strata <= 0 || pilotModes < 3 || pilotModes >= n))
        throw std::invalid_argument("Lang pilot requires propagated strata and 3 <= pilot_modes < modes");
      if (pilotControl && (!pilotModes || exactModes <= 0))
        throw std::invalid_argument("Lang pilot control requires a pilot and a nonempty exact prefix");
      if ((intermediateModes || intermediateDraws) &&
          (!pilotControl || intermediateModes <= pilotModes || intermediateModes >= n ||
           intermediateDraws < draws || intermediateDraws > n))
        throw std::invalid_argument(
          "Multilevel Lang requires pilot_control, pilot_modes < intermediate_modes < modes "
          "and draws <= intermediate_draws <= modes");
      if (strata == 0 && exactModes == 0) return; // IID, with replacement
      if (strata <= 0 || exactModes < 0 || draws > n || strata > (draws-exactModes)/2)
        throw std::invalid_argument(
          "Stratified Lang requires 0 <= exact_modes, strata > 0 and exact_modes + 2*strata <= draws <= modes");
    }
  };

  struct Stratum
  {
    int population = 0;
    std::vector<int> sample;
    std::vector<int> intermediate; // sample is a prefix of this permutation
    Z pilotTotal{};
    double pilotVariance = 0.;
    double inclusion() const { return double(sample.size())/population; }
  };

  struct Estimate
  {
    Z value{}, other{};
    double standardError = 0.;
    std::vector<double> probability;
    std::vector<int> multiplicity;
    Data contribution;
    std::vector<Stratum> groups; // Empty for IID. Group 0 is the exact prefix.
    Data pilot;
    Z control{};
    double pilotSeconds = 0.;
    Data intermediate;
    Z intermediateControl{};
    double intermediateSeconds = 0.;
  };

  // Source-only sampling marginalizes two legs of a triple drawn
  // proportionally to |Bt|. An experimental alternative uses a proxy
  // for the three propagated sink baryons. Neither changes the spin
  // polynomial or any value at a selected mode.
  inline std::vector<double> probabilities(int n, const Local& local, bool propagated,
                                           std::vector<double>* pairs = nullptr)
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
      if (pairs)
      {
        // For fixed source l, rank partners i by sum_j |F[i,j,l]|^2.
        pairs->assign(n*n,0.);
        for (int i = 0; i < n; ++i)
          for (int j = 0; j < n; ++j)
            for (int l = 0; l < n; ++l)
              (*pairs)[i*n+l] += std::norm(v[(i*n+j)*n+l]);
      }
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

  // One small, deterministic square contraction per requested source mode. Restrict
  // all three legs at each end to a common subspace so that the alternating
  // identities and the orientation of the original spin plan still apply.
  inline Data pilotValues(int n, int k, const Local& local, const std::vector<double>& pairs,
                          const sq::detail::Plan& plan, Z common,
                          const std::vector<bool>* selected = nullptr)
  {
    const auto leading = [=](const std::vector<double>& score) {
      std::vector<int> ids(n);
      std::iota(ids.begin(),ids.end(),0);
      std::stable_sort(ids.begin(),ids.end(),[&](int a,int b){ return score[a]>score[b]; });
      ids.resize(k);
      return ids;
    };
    Data values(n), sink(k*k*k), source(k*k*k);
    std::array<Data,4> line;
    sq::Blocks blocks;
    for (int a = 0; a < 4; ++a)
    {
      line[a].resize(k*k);
      blocks[a] = line[a].data();
    }
    for (int l = 0; l < n; ++l)
    {
      if (selected && !(*selected)[l]) continue;
      std::vector<double> score(n);
      for (int i = 0; i < n; ++i) score[i] = pairs[i*n+l];
      score[l] = std::numeric_limits<double>::infinity(); // l becomes column zero
      const auto y = leading(score);
      std::fill(score.begin(),score.end(),0.);
      for (int i = 0; i < n; ++i)
        for (int j : y)
          for (const auto& p : local.prop) score[i] += std::norm(p[i*n+j]);
      const auto x = leading(score);
      for (int i = 0; i < k; ++i)
        for (int j = 0; j < k; ++j)
        {
          for (int a = 0; a < 4; ++a)
            line[a][i*k+j] = local.prop[a][x[i]*n+y[j]];
          for (int u = 0; u < k; ++u)
          {
            sink[(i*k+j)*k+u] = local.sink[(x[i]*n+x[j])*n+x[u]];
            source[(i*k+j)*k+u] = local.source[(y[i]*n+y[j])*n+y[u]];
          }
        }
      sq::detail::Columns col;
      col.index.push_back(0);
      sq::detail::Evaluator work(k,sink.data(),source.data(),blocks,&col);
      for (const auto& [key,terms] : plan) work.contract(key,terms,false);
      values[l] = common*col.values.front();
      if (!sq::detail::finite(values[l])) throw std::invalid_argument("Nonfinite Lang pilot");
    }
    return values;
  }

  // Fix allocations before the random draws or any full X_l are evaluated.
  // Equal-sized rank bands (up to rounding), sampled without replacement.
  inline std::vector<Stratum> stratify(const std::vector<double>& p, const Request& r,
                                      const Data& pilot = {})
  {
    const int n = int(p.size());
    r.validate(n);
    if (!r.strata) throw std::invalid_argument("Missing Lang strata");
    if (pilot.size() != (r.pilotModes ? p.size() : 0))
      throw std::invalid_argument("Wrong number of Lang pilot values");
    std::vector<int> rank(n);
    std::iota(rank.begin(),rank.end(),0);
    std::stable_sort(rank.begin(),rank.end(),[&](int i,int j) { return p[i]>p[j]; });
    std::vector<Stratum> groups(r.strata+1);
    groups[0].population = r.exactModes;
    groups[0].sample.assign(rank.begin(),rank.begin()+r.exactModes);
    if (r.intermediateModes) groups[0].intermediate = groups[0].sample;
    std::vector<double> weight(r.strata+1);
    std::vector<int> count(r.strata+1,2);
    const int tail = n-r.exactModes;
    auto first = rank.begin()+r.exactModes;
    for (int h = 1; h <= r.strata; ++h)
    {
      auto& g = groups[h];
      g.population = tail/r.strata + (h <= tail%r.strata);
      g.sample.assign(first,first+g.population);
      first += g.population;
      double mass = 0.;
      for (int l : g.sample) mass += p[l];
      weight[h] = mass*mass;
      if (!pilot.empty())
      {
        for (int l : g.sample) g.pilotTotal += pilot[l];
        // Do not let rounding of N*y/N turn an exactly constant band
        // into a nonzero variance that would affect the normalization.
        if (std::all_of(g.sample.begin(),g.sample.end(),
                        [&](int l) { return pilot[l]==pilot[g.sample.front()]; })) continue;
        const Z mean = g.pilotTotal/double(g.population);
        for (int l : g.sample) g.pilotVariance += std::norm(pilot[l]-mean);
        g.pilotVariance /= g.population-1;
      }
    }
    if (!pilot.empty())
    {
      // Regularize the Neyman weights N_h^2 S_h^2 with equal weight on
      // the normalized mass model. A constant pilot falls back to mass.
      const auto proxy = [](const Stratum& g) {
        return double(g.population)*g.population*g.pilotVariance;
      };
      const double prior = std::accumulate(weight.begin(),weight.end(),0.);
      double total = 0.;
      for (int h = 1; h <= r.strata; ++h) total += proxy(groups[h]);
      if (!std::isfinite(total)) throw std::invalid_argument("Nonfinite Lang pilot variance");
      if (total > 0.)
        for (int h = 1; h <= r.strata; ++h)
          weight[h] = 0.5*(weight[h]/prior + proxy(groups[h])/total);
    }
    // Greedily minimize sum_h weight_h / count_h, a proxy for the
    // variance. Reserve two per band for an unbiased variance estimate.
    // Continue the same greedy sequence for the larger intermediate
    // sample. Neither the full allocations nor the RNG stream change.
    int budget = r.exactModes+2*r.strata;
    auto extend = [&](int limit)
    {
      for (; budget < limit; ++budget)
      {
        int best = 0;
        double gain = -1.;
        for (int h = 1; h <= r.strata; ++h)
          if (count[h] < groups[h].population)
          {
            const double delta = weight[h]/(double(count[h])*(count[h]+1));
            if (delta > gain) { best = h; gain = delta; }
          }
        ++count[best];
      }
    };
    extend(r.draws);
    const auto full = count;
    extend(r.intermediateDraws);
    // Shuffle entire bands so increasing the budget with the same seed
    // extends each sample without changing the previously selected modes.
    std::mt19937_64 generator(r.seed);
    for (int h = 1; h <= r.strata; ++h)
    {
      auto& sample = groups[h].sample;
      std::shuffle(sample.begin(),sample.end(),generator);
      if (r.intermediateModes)
        groups[h].intermediate.assign(sample.begin(),sample.begin()+count[h]);
      sample.resize(full[h]);
    }
    return groups;
  }

  // Fit on the deterministic prefix only. The two slopes are fixed
  // with respect to all the random tail selections.
  inline Z controlSlope(const Estimate& out, const Data& pilot, double shrink)
  {
    Z dot{};
    double norm = 0.;
    for (int l : out.groups.front().sample)
    {
      dot += out.contribution[l]*std::conj(pilot[l]);
      norm += std::norm(pilot[l]);
    }
    const Z slope = norm > 0. ? shrink*(dot/norm) : Z{};
    if (!sq::detail::finite(slope)) throw std::invalid_argument("Nonfinite Lang control");
    return slope;
  }

  // For nested samples of sizes d <= m <= N, the full sample is
  // conditionally uniform within the intermediate sample. Total variance
  // is F(m) Var(X-A) + (F(d)-F(m)) Var(X-B), F(j)=N(N-j)/j.
  // Both sample variances use only the d paired full observations.
  inline double addMultilevelBand(Estimate& out, const Stratum& g)
  {
    const int d = int(g.sample.size()), m = int(g.intermediate.size()), N = g.population;
    const auto coarse = [&](int l) { return out.control*out.pilot[l]; };
    const auto middle = [&](int l) { return out.intermediateControl*out.intermediate[l]; };
    Z correction{}, residual{}, raw{};
    for (int l : g.intermediate) correction += middle(l)-coarse(l);
    for (int l : g.sample)
    {
      raw += out.contribution[l]-coarse(l);
      residual += out.contribution[l]-middle(l);
    }
    out.value += out.control*g.pilotTotal + double(N)/m*correction + double(N)/d*residual;
    const Z mean0 = raw/double(d), mean1 = residual/double(d);
    double s0 = 0., s1 = 0.;
    for (int l : g.sample)
    {
      s0 += std::norm(out.contribution[l]-coarse(l)-mean0);
      s1 += std::norm(out.contribution[l]-middle(l)-mean1);
    }
    return (double(N)*(N-m)/m*s0 + double(N)*N*(m-d)/m/d*s1)/(d-1);
  }

  inline Estimate estimate(int n, const Z* sink, const Z* source,
                           const sq::Blocks& p, const sq::Poly& poly,
                           Z common, const Request& r)
  {
    r.validate(n);
    const Local localized(n,sink,source,p,r.sink,r.source);
    Estimate out;
    const auto plan = sq::detail::makePlan(poly);
    std::vector<double> pairs;
    const auto start = std::chrono::steady_clock::now();
    out.probability = probabilities(n,localized,r.propagated,r.pilotModes ? &pairs : nullptr);
    if (r.pilotModes)
    {
      out.pilot = pilotValues(n,r.pilotModes,localized,pairs,plan,common);
      out.pilotSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();
    }
    out.multiplicity.resize(n);
    out.contribution.resize(n);
    if (r.strata)
    {
      out.groups = stratify(out.probability,r,out.pilot);
      for (const auto& g : out.groups)
        for (int l : g.sample) out.multiplicity[l] = 1;
      if (r.intermediateModes)
      {
        const auto begin = std::chrono::steady_clock::now();
        std::vector<bool> mask(n,false);
        for (const auto& g : out.groups)
          for (int l : g.intermediate) mask[l] = true;
        out.intermediate = pilotValues(n,r.intermediateModes,localized,pairs,plan,common,&mask);
        out.intermediateSeconds =
          std::chrono::duration<double>(std::chrono::steady_clock::now()-begin).count();
      }
    }
    else
    {
      std::mt19937_64 generator(r.seed);
      std::discrete_distribution<int> pick(out.probability.begin(),out.probability.end());
      out.probability = pick.probabilities();
      for (int d = 0; d < r.draws; ++d) ++out.multiplicity[pick(generator)];
    }

    sq::detail::Columns selected;
    for (int l = 0; l < n; ++l)
      if (out.multiplicity[l]) selected.index.push_back(l);
    const auto blocks = localized.blocks();
    sq::detail::Evaluator work(n,localized.sink.data(),localized.source.data(),blocks,&selected);
    for (const auto& [key,terms] : plan)
      work.contract(key,terms,false);

    // Each X_l contains the sum over all seven squares, including signs.
    // The same draw is used in every term of that sum.
    for (std::size_t i = 0; i < selected.index.size(); ++i)
      out.contribution[selected.index[i]] = common * selected.values[i];
    if (r.strata)
    {
      if (r.pilotControl) out.control = controlSlope(out,out.pilot,0.5);
      if (r.intermediateModes) out.intermediateControl = controlSlope(out,out.intermediate,0.75);
      // Expand each sample by inverse inclusion probability. Estimate
      // the finite-population variance from complex within-band scatter.
      double variance = 0.;
      for (const auto& g : out.groups)
      {
        const int m = int(g.sample.size()), N = g.population;
        if (!m) continue; // optional empty exact prefix
        Z sum{};
        if (m == N)
        {
          for (int l : g.sample) sum += out.contribution[l];
          out.value += sum;
          continue;
        }
        if (int(g.intermediate.size()) > m)
        {
          variance += addMultilevelBand(out,g);
          continue;
        }
        const auto residual = [&](int l) {
          return r.pilotControl ? out.contribution[l]-out.control*out.pilot[l] : out.contribution[l];
        };
        for (int l : g.sample) sum += residual(l);
        out.value += out.control*g.pilotTotal + sum/g.inclusion();
        const Z mean = sum/double(m);
        double scatter = 0.;
        for (int l : g.sample) scatter += std::norm(residual(l)-mean);
        variance += double(N)*(N-m)/m * (scatter/(m-1));
      }
      out.standardError = std::sqrt(variance);
      return out;
    }
    // IID complex mean-square error includes repeated draws.
    for (int l : selected.index)
      out.value += double(out.multiplicity[l])*out.contribution[l]/out.probability[l];
    out.value /= double(r.draws);
    double scatter = 0.;
    for (int l : selected.index)
      scatter += out.multiplicity[l]*std::norm(out.contribution[l]/out.probability[l]-out.value);
    out.standardError = std::sqrt(scatter/(double(r.draws)*(r.draws-1)));
    return out;
  }
}
