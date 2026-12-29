#pragma once

#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <map>
#include <utility>
#include <vector>

namespace Hadron::pfaffian_detail
{
  // For fixed ordered spectators C,D collect W[r,a,b] multiplying
  // tr(A_a B_b C D). A relation on a must hold for every (r,b), and
  // one on b must hold for every (r,a). An absent entry is zero.
  struct FourCycleWeights
  {
    using Id = std::size_t;
    using Complex = std::complex<double>;
    using Phase = std::array<int,2>;
    using Vector = std::map<std::array<Id,2>,Complex>;
    using Axis = std::map<Id,Vector>;
    using Classes = std::map<Id,std::vector<std::pair<Id,Phase>>>;
    Axis left, right;

    void add(Id r, Id a, Id b, Complex weight)
    {
      left[a].emplace(std::array{r,b}, weight);
      right[b].emplace(std::array{r,a}, weight);
    }

    // FastTwoSum with the larger operand first. The inverse subtraction
    // also checks that no low bits were lost in a rounded sum. Work on
    // the stored binary64 coefficients, with no numerical rank tolerance.
    static bool exactSum(double a, double b, double expected)
    {
#ifdef __FAST_MATH__
      // Reassociation can erase the residual check. Decline folding.
      return false;
#else
      if (std::abs(a) < std::abs(b)) std::swap(a,b);
      const double sum = a+b;
      return std::isfinite(sum) && sum == expected && sum-a == b;
#endif
    }

    static bool matches(Complex x, Complex y, Phase phase)
    {
      const auto [u,v] = phase;
      return exactSum(u*x.real(), -v*x.imag(), y.real()) &&
             exactSum(u*x.imag(),  v*x.real(), y.imag());
    }

    // These eight Gaussian integer multipliers suffice for the a1
    // blocks. Preserve unrecognized relations as independent vectors.
    static Phase proportional(const Vector& base, const Vector& candidate)
    {
      if (base.empty() || base.size() != candidate.size()) return {};
      for (int u : {1,0,-1})
        for (int v : {0,1,-1})
        {
          if (!u && !v) continue;
          auto a = base.begin(), b = candidate.begin();
          while (a != base.end() && a->first == b->first &&
                 matches(a->second, b->second, {u,v})) { ++a; ++b; }
          if (a == base.end()) return {u,v};
        }
      return {};
    }

    // Every class defines A'_i = A_i + sum_a phase_a A_a, and likewise
    // for B. The surviving entries of W are the original representatives.
    static Classes factor(const Axis& axis)
    {
      Classes result;
      for (const auto& [id, weights] : axis)
      {
        bool folded = false;
        for (auto& [base, terms] : result)
        {
          const Phase phase = proportional(axis.at(base), weights);
          if (phase == Phase{}) continue;
          terms.emplace_back(id,phase);
          folded = true;
          break;
        }
        if (!folded) result.try_emplace(id);
      }
      return result;
    }
  };
}
