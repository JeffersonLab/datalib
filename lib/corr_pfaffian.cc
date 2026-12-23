// Binary Pfaffian plans. Version 1 is the original Redstar field-word stream.
// Version 2 appends the single-hadron coefficient table for standalone readers.
#include "datalib/graph/corr_pfaffian.h"
#include "graph_map_io.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <set>

namespace Hadron
{
  namespace
  {
    constexpr char magic[] = "redstar_corr_pfaffian";

    void checkHeader(const CorrPfaffianHeader& h)
    {
      if (h.version != 1 && h.version != CorrPfaffianFormatVersion)
        throw std::invalid_argument("Unsupported Redstar Pfaffian binary version");
      if (h.lattice_size.size() != 4 || h.decay_direction < 0 || h.decay_direction >= 4 ||
          *std::min_element(h.lattice_size.begin(), h.lattice_size.end()) < 1 ||
          h.time_extent < 1 || h.time_extent > h.lattice_size[h.decay_direction] ||
          h.boundary_sign != -1 || h.correlator_count < 1 ||
          (h.convert_ud_to_light && h.convert_ud_to_strange) ||
          h.ensemble.size() >= 65536 || h.ensemble.find_first_of("\n\0", 0, 2) != std::string::npos)
        throw std::invalid_argument("Invalid Redstar Pfaffian header");
    }

    // Retain the v1 ProdQuarkExpr wire order without linking ADAT or Redstar.
    void readWord(BinaryReader& bin, PfaffianWord& word)
    {
      int fields;
      read(bin, fields);
      if (fields <= 0)
        throw std::invalid_argument("Empty Pfaffian word");
      for (int i = 0; i < fields; ++i)
      {
        auto& field = word.prod.emplace_back();
        read(bin, field.conj);
        read(bin, field.flavor);
        read(bin, field.quark_num.hadron_num);
        read(bin, field.quark_num.slot_num);
      }
      int vertices;
      read(bin, vertices);
      if (vertices <= 0 || vertices > fields)
        throw std::invalid_argument("Invalid Pfaffian vertex count");
      for (int i = 0; i < vertices; ++i)
      {
        int id;
        read(bin, id);
        auto [it, inserted] = word.vertices.try_emplace(id);
        if (!inserted)
          throw std::invalid_argument("Duplicate Pfaffian vertex ID");
        read(bin, it->second);
      }
    }

    void writeWord(BinaryWriter& bin, const PfaffianWord& word)
    {
      write(bin, static_cast<int>(word.prod.size()));
      for (const auto& field : word.prod)
      {
        write(bin, field.conj);
        write(bin, field.flavor);
        write(bin, field.quark_num.hadron_num);
        write(bin, field.quark_num.slot_num);
      }
      write(bin, word.vertices);
    }

    // Creation fields carry bars. Accumulate from the final point backwards
    // to get the net quarks crossing each temporal boundary.
    Array1dO<int> netQuarks(const PfaffianWord& word, int points)
    {
      Array1dO<int> counts(points);
      std::set<std::pair<int, int>> slots;
      for (const auto& field : word.prod)
      {
        const auto [id, slot] = field.quark_num;
        const auto found = word.vertices.find(id);
        if (found == word.vertices.end() || slot <= 0 || !slots.emplace(id, slot).second)
          throw std::invalid_argument("Invalid Pfaffian field binding");
        const int point = found->second.second;
        if (point < 1 || point > points)
          throw std::invalid_argument("Pfaffian vertex outside NPoint list");
        counts[point] += field.conj ? 1 : -1;
      }
      for (const auto& [id, vertex] : word.vertices)
      {
        const char type = vertex.first.type;
        const int rank = type == 'B' ? 3 : type == 'T' ? 4 : 2;
        for (int slot = 1; slot <= rank; ++slot)
          if (!slots.erase({id, slot}))
            throw std::invalid_argument("Missing Pfaffian tensor slot");
      }
      if (!slots.empty())
        throw std::invalid_argument("Excess Pfaffian tensor slots");
      for (int i = points - 1; i > 0; --i)
        counts[i] += counts[i + 1];
      return counts;
    }

    // Validate the same invariants for generated and deserialized plans.
    struct Inventory
    {
      MapObject<KeyHadronSUNClassNPartNPtCorr_t, int> keys;
      MapObject<HadronDispVertex_t, int> vertices;

      Array1dO<int> add(const PfaffianCorrelator& corr)
      {
        const int points = corr.key.npoint.size();
        if (!points || corr.terms.empty() || corr.terms.size() > INT_MAX || keys.exist(corr.key))
          throw std::invalid_argument("Invalid or duplicate Pfaffian correlator");
        keys.insert(corr.key, 1);
        Array1dO<int> counts;
        for (const auto& term : corr.terms)
        {
          if (!std::isfinite(std::abs(term.weight)) || term.word.prod.empty())
            throw std::invalid_argument("Invalid Pfaffian term");
          if (term.pairing != compilePfaffianPairing(pfaffianFlavorWord(term.word)))
            throw std::invalid_argument("Pfaffian pairing does not match its field word");
          const auto current = netQuarks(term.word, points);
          if (!counts.size())
            counts = current;
          else if (counts != current)
            throw std::invalid_argument("Inconsistent quark counts in Pfaffian terms");
          for (const auto& [id, vertex] : term.word.vertices)
            vertices.insert(vertex.first, 1);
        }
        return counts;
      }

      void checkCoefficients(const CorrPfaffianMap_t& map) const
      {
        if (map.header.version == 1)
        {
          if (map.vertex_coeff_map.size())
            throw std::invalid_argument("Version 1 cannot store vertex coefficients");
          return;
        }
        if (map.vertex_coeff_map.size() != vertices.size())
          throw std::invalid_argument("Wrong Pfaffian vertex coefficient count");
        for (const auto& [vertex, flavors] : map.vertex_coeff_map)
        {
          if (!vertices.exist(vertex) || !flavors.size())
            throw std::invalid_argument("Invalid Pfaffian vertex coefficients");
          for (const auto& [flavor, derivatives] : flavors)
            for (const auto& [derivative, spins] : derivatives)
              for (const auto& [spin, weight] : spins)
                if (!std::isfinite(std::abs(weight)))
                  throw std::invalid_argument("Nonfinite Pfaffian vertex coefficient");
        }
      }
    };
  }

  std::string pfaffianFlavorWord(const PfaffianWord& word)
  {
    std::string result;
    result.reserve(word.prod.size());
    for (const auto& field : word.prod)
    {
      const auto flavor = static_cast<unsigned char>(field.flavor);
      if (!std::islower(flavor))
        throw std::invalid_argument("Expected lowercase Pfaffian field flavor");
      result.push_back(field.conj ? std::toupper(flavor) : flavor);
    }
    return result;
  }

  void write(BinaryWriter& bin, const CorrPfaffianHeader& h)
  {
    checkHeader(h);
    write(bin, std::string(magic));
    write(bin, h.version);
    write(bin, h.time_extent);
    write(bin, h.boundary_sign);
    write(bin, h.lattice_size);
    write(bin, h.decay_direction);
    write(bin, h.ensemble);
    write(bin, h.convert_ud_to_light);
    write(bin, h.convert_ud_to_strange);
    write(bin, h.correlator_count);
  }

  void read(BinaryReader& bin, CorrPfaffianHeader& h)
  {
    std::string tag;
    read(bin, tag, 64);
    if (tag != magic)
      throw std::invalid_argument("Not a Redstar Pfaffian binary");
    read(bin, h.version);
    read(bin, h.time_extent);
    read(bin, h.boundary_sign);
    read(bin, h.lattice_size);
    read(bin, h.decay_direction);
    read(bin, h.ensemble, 65536);
    read(bin, h.convert_ud_to_light);
    read(bin, h.convert_ud_to_strange);
    read(bin, h.correlator_count);
    checkHeader(h);
  }

  void write(BinaryWriter& bin, const PfaffianPairing& p)
  {
    write(bin, p.sign);
    write(bin, p.rows);
    write(bin, p.columns);
    write(bin, p.allowed_columns);
  }

  void read(BinaryReader& bin, PfaffianPairing& p)
  {
    read(bin, p.sign);
    read(bin, p.rows);
    read(bin, p.columns);
    read(bin, p.allowed_columns);
  }

  void readPfaffianPairing(BinaryReader& bin, const std::string& word, PfaffianPairing& p)
  {
    read(bin, p);
    if (p != compilePfaffianPairing(word))
      throw std::invalid_argument("Pfaffian pairing does not match its field word");
  }

  void write(BinaryWriter& bin, const CorrPfaffianMap_t& map)
  {
    if (map.corrs.size() > INT_MAX)
      throw std::invalid_argument("Too many Pfaffian correlators");
    auto header = map.header;
    header.correlator_count = static_cast<int>(map.corrs.size());
    Inventory inventory;
    for (const auto& corr : map.corrs)
      inventory.add(corr);
    inventory.checkCoefficients(map);

    write(bin, header);
    for (const auto& corr : map.corrs)
    {
      write(bin, corr.key);
      write(bin, static_cast<int>(corr.terms.size()));
      for (const auto& term : corr.terms)
      {
        writeWord(bin, term.word);
        write(bin, term.weight);
        write(bin, term.pairing);
      }
    }
    if (header.version >= 2)
      write(bin, map.vertex_coeff_map);
  }

  void read(BinaryReader& bin, CorrPfaffianMap_t& map)
  {
    read(bin, map.header);
    map.corrs.clear();
    map.vertex_coeff_map.clear();
    map.term_count = 0;
    Inventory inventory;
    for (int i = 0; i < map.header.correlator_count; ++i)
    {
      auto& corr = map.corrs.emplace_back();
      read(bin, corr.key);
      int count;
      read(bin, count);
      if (count <= 0)
        throw std::invalid_argument("Invalid Pfaffian term count");
      for (int j = 0; j < count; ++j)
      {
        auto& term = corr.terms.emplace_back();
        readWord(bin, term.word);
        read(bin, term.weight);
        read(bin, term.pairing);
      }
      corr.counts = inventory.add(corr);
      map.term_count += corr.terms.size();
    }
    if (map.header.version >= 2)
      read(bin, map.vertex_coeff_map);
    inventory.checkCoefficients(map);
    map.vertices = inventory.vertices.keys();
    if (bin.fail())
      throw std::runtime_error("Incomplete Redstar Pfaffian data");
  }

  CorrPfaffianMap_t readCorrPfaffianMap(const std::string& path)
  {
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
      throw std::runtime_error("Cannot open " + path);
    BinaryBufferReader bin(std::string(std::istreambuf_iterator<char>(stream), {}));
    CorrPfaffianMap_t map;
    read(bin, map);
    if (!bin.atEnd())
      throw std::invalid_argument("Trailing data after Redstar Pfaffian map");
    return map;
  }
}
