#ifndef DATALIB_GRAPH_CORR_PFAFFIAN_H
#define DATALIB_GRAPH_CORR_PFAFFIAN_H

#include "datalib/graph/hadron_disp_vertex.h"
#include "datalib/graph/hadron_sun_class_npart_npt_corr.h"
#include "datalib/graph/single_hadron_coeffs.h"

#include <array>
#include <cctype>
#include <climits>
#include <complex>
#include <functional>
#include <memory>
#include <stdexcept>
#include <utility>
#include <string>
#include <vector>

namespace Hadron
{
  inline constexpr int CorrPfaffianFormatVersion = 2;
  inline constexpr int CorrPfaffianEndpointVersion = 3;

  struct CorrPfaffianHeader
  {
    int version = CorrPfaffianFormatVersion;
    int time_extent = 0;    // Nt_corr, not the full lattice extent
    int boundary_sign = 0;
    std::vector<int> lattice_size;
    int decay_direction = 0;
    std::string ensemble;
    bool convert_ud_to_light = false;
    bool convert_ud_to_strange = false;
    int correlator_count = 0;
  };

  // A portable representation of the Redstar field word. A vertex ID
  // identifies an occurrence, not necessarily a distinct operator.
  struct PfaffianField
  {
    bool conj = false;
    char flavor = 0;
    struct Location
    {
      int hadron_num = 0;
      int slot_num = 0;     // one-based tensor axis
    } quark_num;
  };

  struct PfaffianWord
  {
    std::vector<PfaffianField> prod;
    std::map<int, std::pair<HadronDispVertex_t, int>> vertices; // ID -> vertex and one-based point
  };

  // rows and columns index the field word. allowed_columns indexes
  // columns, not the field word. All three use zero-based indices.
  struct PfaffianPairing
  {
    std::vector<int> rows;
    std::vector<int> columns;
    std::vector<std::vector<int>> allowed_columns;
    int sign = 1;
    bool operator==(const PfaffianPairing&) const = default;
  };

  struct PfaffianTerm
  {
    PfaffianWord word;
    std::complex<double> weight;
    PfaffianPairing pairing;
  };

  // A single point need not have balanced flavors. Its ordered fields
  // acquire a pairing only after the endpoints have been joined.
  struct PfaffianFactor
  {
    PfaffianWord word; // dense local vertex IDs 1..N, original field order
    std::complex<double> weight;
  };

  struct PfaffianEndpoint
  {
    int point = 0;
    KeyHadronSUNClassNPartNPtCorr_t::NPoint_t key;
    std::vector<PfaffianFactor> factors;
  };
  using PfaffianEndpointPtr = std::shared_ptr<const PfaffianEndpoint>;

  struct PfaffianCorrelator
  {
    KeyHadronSUNClassNPartNPtCorr_t key;
    std::vector<PfaffianTerm> terms;
    Datalib::Model::Array1dO<int> counts;  // derived on read, for boundary crossings
    std::vector<PfaffianEndpointPtr> endpoints; // v3 only, in NPoint order

    std::size_t termCount() const;
  };

  // The reference passed to the visitor is valid only during the call.
  // The v3 traversal retains one joined word, irrespective of matrix size.
  void forEachPfaffianTerm(const PfaffianCorrelator&,
                           const std::function<void(const PfaffianTerm&)>&);

  struct CorrPfaffianMap_t
  {
    CorrPfaffianHeader header;
    std::vector<PfaffianCorrelator> corrs;
    // Version 2 adds the same operator data as a version-4 CorrGraphMap_t.
    Datalib::Model::MapObject<HadronDispVertex_t, MapSingleHadronQuarkFlavorColorSpin_t> vertex_coeff_map;

    // Derived on read. Version 1 lacks the table and needs a Redstar factory.
    std::vector<HadronDispVertex_t> vertices;
    std::size_t term_count = 0;
    std::vector<PfaffianEndpointPtr> endpoints; // unique expansions in v3
    std::size_t factorCount() const;
  };

  void read(Datalib::Binary::BinaryReader&, CorrPfaffianHeader&);
  void write(Datalib::Binary::BinaryWriter&, const CorrPfaffianHeader&);
  void read(Datalib::Binary::BinaryReader&, PfaffianPairing&);
  void write(Datalib::Binary::BinaryWriter&, const PfaffianPairing&);
  std::string pfaffianFlavorWord(const PfaffianWord&);
  void readPfaffianPairing(Datalib::Binary::BinaryReader&, const std::string& word, PfaffianPairing&);
  void read(Datalib::Binary::BinaryReader&, CorrPfaffianMap_t&);
  void write(Datalib::Binary::BinaryWriter&, const CorrPfaffianMap_t&);
  CorrPfaffianMap_t readCorrPfaffianMap(const std::string& path);

  // Redstar's flavor word uses upper case for an antiquark.
  inline PfaffianPairing compilePfaffianPairing(const std::string& flavors)
  {
    if (flavors.size() > INT_MAX)
      throw std::invalid_argument("Pfaffian field word is too long");
    PfaffianPairing plan;
    std::array<int, UCHAR_MAX + 1> balance{};
    for (int i = 0; i < static_cast<int>(flavors.size()); ++i)
    {
      const auto flavor = static_cast<unsigned char>(flavors[i]);
      if (std::tolower(flavor) == 'g')
        throw std::invalid_argument("Pfaffian compiler does not support glueball fields");
      const bool antiquark = std::isupper(flavor);
      (antiquark ? plan.columns : plan.rows).push_back(i);
      balance[std::tolower(flavor)] += antiquark ? -1 : 1;
    }

    for (int count : balance)
      if (count != 0)
      {
        plan.sign = 0;
        return plan;
      }

    for (int quark : plan.rows)
    {
      std::vector<int> columns;
      for (int j = 0; j < static_cast<int>(plan.columns.size()); ++j)
        if (std::toupper(static_cast<unsigned char>(flavors[quark])) == flavors[plan.columns[j]])
          columns.push_back(j);
      plan.allowed_columns.push_back(columns);
    }

    // Move all barred occurrences after quarks, then reverse their
    // order. Together these give the sign relating Pf(W) to det(P).
    for (int quark : plan.rows)
      for (int antiquark : plan.columns)
        if (antiquark < quark)
          plan.sign = -plan.sign;

    // The determinant uses the antiquarks in reverse order in the field word.
    for (std::size_t i = 0; i < plan.columns.size(); ++i)
      if (i % 2 != 0)
        plan.sign = -plan.sign;

    return plan;
  }

  // The callback resolves the two original field occurrences at fixed
  // elemental indices. Flavor and field-order signs are already in the plan.
  template<class Propagator>
  std::complex<double> evaluatePfaffianPairing(const PfaffianPairing& plan,
                                               Propagator propagator)
  {
    using Complex = std::complex<double>;
    if (plan.sign == 0)
      return {};

    const std::size_t size = plan.rows.size();
    std::vector<std::vector<Complex>> matrix(size, std::vector<Complex>(size));
    for (std::size_t i = 0; i < size; ++i)
      for (int j : plan.allowed_columns[i])
        matrix[i][j] = propagator(plan.rows[i], plan.columns[j]);

    Complex result(plan.sign);
    for (std::size_t k = 0; k < size; ++k)
    {
      std::size_t pivot = k;
      for (std::size_t i = k + 1; i < size; ++i)
        if (std::abs(matrix[i][k]) > std::abs(matrix[pivot][k]))
          pivot = i;
      if (matrix[pivot][k] == Complex{})
        return {};
      if (pivot != k)
      {
        std::swap(matrix[pivot], matrix[k]);
        result = -result;
      }

      result *= matrix[k][k];
      for (std::size_t i = k + 1; i < size; ++i)
      {
        const Complex factor = matrix[i][k] / matrix[k][k];
        for (std::size_t j = k + 1; j < size; ++j)
          matrix[i][j] -= factor * matrix[k][j];
      }
    }
    return result;
  }
}
#endif
