/*! \file
 * \brief Inspect a Pfaffian map without loading a gauge configuration.
 */
#include <datalib/graph/corr_pfaffian.h>

#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
  void printIndices(const std::vector<int>& indices)
  {
    std::cout << '[';
    for (std::size_t i = 0; i < indices.size(); ++i)
      std::cout << (i ? ", " : "") << indices[i];
    std::cout << ']';
  }

  void inspect(const Hadron::CorrPfaffianMap_t& map, const char* requested)
  {
    std::map<std::size_t, std::size_t> orders;
    std::set<std::string> words;
    std::size_t unbalanced = 0;
    const Hadron::PfaffianCorrelator* example = nullptr;
    Hadron::PfaffianTerm selected;
    const auto consider = [&](const auto& corr, const auto& candidate, std::size_t count) {
      const auto word = Hadron::pfaffianFlavorWord(candidate.word);
      words.insert(word);
      if (candidate.pairing.sign)
        orders[candidate.pairing.rows.size()] += count;
      else
        unbalanced += count;

      if (requested && word != requested) return;
      if (!example || (candidate.pairing.sign &&
          (!selected.pairing.sign || word.size() < selected.word.prod.size())))
      {
        example = &corr;
        selected = candidate;
      }
    };

    // Pairing depends only on the original flavor word. Combine identical
    // endpoint words for the histogram and join one real example per class.
    struct Group
    {
      Hadron::PfaffianEndpointPtr representative;
      std::size_t count = 0;
    };
    std::map<const Hadron::PfaffianEndpoint*, std::map<std::string, Group>> groups;
    for (const auto& e : map.endpoints)
      for (const auto& factor : e->factors)
      {
        auto& group = groups[e.get()][Hadron::pfaffianFlavorWord(factor.word)];
        if (!group.count++)
        {
          auto one = std::make_shared<Hadron::PfaffianEndpoint>();
          one->point = e->point;
          one->key = e->key;
          one->factors.push_back(factor);
          group.representative = std::move(one);
        }
      }
    for (const auto& corr : map.corrs)
    {
      if (corr.endpoints.empty())
      {
        for (const auto& candidate : corr.terms) consider(corr, candidate, 1);
        continue;
      }
      Hadron::PfaffianCorrelator sample;
      const auto visit = [&](auto&& self, std::size_t i, std::size_t count) -> void {
        if (i == corr.endpoints.size())
        {
          Hadron::forEachPfaffianTerm(sample, [&](const auto& t) { consider(corr, t, count); });
          return;
        }
        for (const auto& [word, group] : groups.at(corr.endpoints[i].get()))
        {
          sample.endpoints.push_back(group.representative);
          self(self, i+1, count * group.count);
          sample.endpoints.pop_back();
        }
      };
      visit(visit, 0, 1);
    }
    const auto* term = &selected;
    if (!example)
      throw std::runtime_error(requested ? std::string("No term with field word ") + requested
                                         : "No terms in Pfaffian map");

    const auto& h = map.header;
    std::cout << "Version = " << h.version << '\n'
              << "Nt_corr = " << h.time_extent << '\n'
              << "bc_spec = " << h.boundary_sign << '\n'
              << "Lattice size =";
    for (int n : h.lattice_size)
      std::cout << ' ' << n;
    std::cout << "\nDecay direction = " << h.decay_direction << '\n'
              << "ensemble= " << h.ensemble << '\n'
              << "convertUDtoL = " << h.convert_ud_to_light << '\n'
              << "convertUDtoS = " << h.convert_ud_to_strange << '\n'
              << "Number of corrs = " << map.corrs.size() << '\n'
              << "Number of terms = " << map.term_count << '\n'
              << "Number of distinct flavor words = " << words.size() << '\n'
              << "Number of vertices = " << map.vertices.size() << '\n'
              << "Number of vertex coeffs = " << map.vertex_coeff_map.size() << '\n'
              << "Zero terms from flavor imbalance = " << unbalanced << '\n'
              << "Terms by determinant order\n";
    for (const auto& [order, count] : orders)
      std::cout << "  " << order << " x " << order << " = " << count << '\n';

    if (!map.endpoints.empty())
      std::cout << "Number of endpoints = " << map.endpoints.size() << '\n'
                << "Number of stored factors = " << map.factorCount() << '\n';
    const auto& plan = term->pairing;
    std::cout << "\nExample correlator (" << example->termCount()
              << (example->termCount() == 1 ? " term)\n" : " terms)\n")
              << example->key
              << "Field word = " << Hadron::pfaffianFlavorWord(term->word) << '\n'
              << std::setprecision(std::numeric_limits<double>::max_digits10)
              << "Weight = " << term->weight << '\n'
              << "Field-order sign = " << plan.sign << '\n'
              << "Rows (zero-based field positions) = ";
    printIndices(plan.rows);
    std::cout << "\nColumns (zero-based field positions) = ";
    printIndices(plan.columns);
    std::cout << "\nAllowed columns per row (zero-based column indices) = [";
    for (std::size_t i = 0; i < plan.allowed_columns.size(); ++i)
    {
      if (i) std::cout << ", ";
      printIndices(plan.allowed_columns[i]);
    }
    std::cout << "]\nField bindings (point, vertex ID, slot) =";
    for (const auto& field : term->word.prod)
    {
      const auto& loc = field.quark_num;
      const auto point = term->word.vertices.at(loc.hadron_num).second;
      std::cout << " (" << point << ", " << loc.hadron_num << ", " << loc.slot_num << ')';
    }
    std::cout << '\n';
  }
}

int main(int argc, char* argv[])
{
  if (argc != 2 && argc != 3)
  {
    std::cerr << "Usage: " << argv[0] << " <input bin file> [field-word]\n";
    return 1;
  }
  try
  {
    inspect(Hadron::readCorrPfaffianMap(argv[1]), argc == 3 ? argv[2] : nullptr);
    return 0;
  }
  catch (const std::exception& e) { std::cerr << argv[0] << ": " << e.what() << '\n'; }
  catch (const std::string& e) { std::cerr << argv[0] << ": " << e << '\n'; }
  return 1;
}
