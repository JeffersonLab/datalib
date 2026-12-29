#pragma once

#include <datalib/superb/pfaffian_spin_blocks.h>
#include <vector>

namespace Hadron::pfaffian_detail
{
  // A node denotes one matrix value, independently of the physical slot
  // that holds it. The masks are valid for one time binding only.
  class SpinDemand
  {
  public:
    using Id = std::size_t;
    using Mask = SpinBlocks::Mask;
    struct Counts
    {
      Id products = 0, available = 0, required = 0, possible = 0, executed = 0;
    };

    Id input(const Tensor& x, int n)
    {
      return append(Input, 0, 0, SpinBlocks::support(x,n));
    }

    Id sum(Id a, Id b) { return append(Add, a, b, mask(a) | mask(b)); }
    Id product(Id a, Id b) { return append(Multiply, a, b, SpinBlocks::product(mask(a),mask(b))); }
    Mask mask(Id id) const { return ops.at(id).support; }
    Mask needed(Id id) const { return ops.at(id).wanted; }
    void keep(Id id) { require(id, SpinBlocks::full); }
    void diagonal(Id id) { require(id, 0x8421); }

    // Tr(AB) pairs (i,j) with (j,i), with no complex conjugation.
    Mask trace(Id a, Id b)
    {
      require(a, SpinBlocks::transpose(mask(b)));
      require(b, SpinBlocks::transpose(mask(a)));
      return mask(a) & SpinBlocks::transpose(mask(b));
    }

    void propagate()
    {
      // With topological numbering every consumer has contributed before
      // we visit its operands. Sums can cancel, so their support is a union.
      for (auto it = ops.rbegin(); it != ops.rend(); ++it)
      {
        const auto [kind,a,b,support,wanted] = *it;
        if (kind == Add)
        {
          require(a, wanted);
          require(b, wanted);
        }
        else if (kind == Multiply)
        {
          require(a, SpinBlocks::product(wanted, SpinBlocks::transpose(mask(b))));
          require(b, SpinBlocks::product(SpinBlocks::transpose(mask(a)), wanted));
        }
      }
    }

    // Compare cubic work on this very schedule before and after pruning.
    // An unrequested block must read as zero even in recycled storage.
    bool multiply(Id id, const Tensor& x, const Tensor& y, Tensor& out, int n, Counts& counts) const
    {
      const auto [kind,a,b,support,wanted] = ops.at(id);
      if (kind != Multiply) throw std::logic_error("Invalid spin product id");
      const Mask left = mask(a), right = mask(b);
      ++counts.products;
      counts.available += std::popcount(support);
      counts.required += std::popcount(wanted);
      counts.possible += SpinBlocks::cost(left, right, support);
      counts.executed += SpinBlocks::cost(left, right, wanted);
      if (wanted == SpinBlocks::full && left == wanted && right == wanted)
      {
        pfaffian_detail::multiply(x, y, out, n);
        return false;
      }
      SpinBlocks::multiply(x, y, out, n, left, right, wanted);
      return wanted != 0;
    }

  private:
    enum Kind { Input, Add, Multiply };
    struct Op { Kind kind; Id a, b; Mask support, wanted; };
    std::vector<Op> ops;

    Id append(Kind kind, Id a, Id b, Mask support)
    {
      ops.push_back({kind,a,b,support,0});
      return ops.size()-1;
    }
    void require(Id id, Mask wanted)
    {
      auto& op = ops.at(id);
      op.wanted |= wanted & op.support;
    }
  };
}
