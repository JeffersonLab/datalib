// Binary Pfaffian plans. Version 1 is the original Redstar field-word stream.
// Version 2 appends the single-hadron coefficient table for standalone readers.
// Version 3 stores endpoint expansions and ordered references to them.
#include "datalib/graph/corr_pfaffian.h"
#include "graph_map_io.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <set>

namespace Hadron
{
  namespace
  {
    constexpr char magic[] = "redstar_corr_pfaffian";

    void checkHeader(const CorrPfaffianHeader& h)
    {
      if (h.version != 1 && h.version != CorrPfaffianFormatVersion &&
          h.version != CorrPfaffianEndpointVersion)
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
    Array1dO<int> netQuarks(const PfaffianWord& word, int points, int endpoint = 0)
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
        if (endpoint ? point != endpoint : point < 1 || point > points)
          throw std::invalid_argument("Pfaffian vertex outside NPoint list");
        counts[endpoint ? 1 : point] += field.conj ? 1 : -1;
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
      std::map<const PfaffianEndpoint*, int> ids;
      std::set<std::pair<int, std::string>> labels;
      std::vector<int> charges;
      std::set<int> referenced;

      void addEndpoint(const PfaffianEndpointPtr& e)
      {
        if (!e || e->point < 1 || e->factors.empty() || e->factors.size() > INT_MAX)
          throw std::invalid_argument("Invalid Pfaffian endpoint");
        BinaryBufferWriter key;
        write(key, e->key);
        if (!labels.emplace(e->point, key.str()).second)
          throw std::invalid_argument("Duplicate Pfaffian endpoint");
        ids.emplace(e.get(), int(charges.size()));
        bool first = true;
        for (const auto& factor : e->factors)
        {
          const auto& w = factor.word;
          if (w.prod.empty() || w.prod.size() > INT_MAX || !std::isfinite(std::abs(factor.weight)))
            throw std::invalid_argument("Invalid Pfaffian factor");
          if (pfaffianFlavorWord(w).find_first_of("gG") != std::string::npos)
            throw std::invalid_argument("Unsupported glueball in Pfaffian factor");
          const int charge = netQuarks(w, 1, e->point)[1];
          if (first) { charges.push_back(charge); first = false; }
          else if (charge != charges.back())
            throw std::invalid_argument("Inconsistent quark counts in Pfaffian factors");
          int local = 0;
          for (const auto& [id, vertex] : w.vertices)
          {
            if (id != ++local) throw std::invalid_argument("Nonlocal Pfaffian occurrence ID");
            vertices.insert(vertex.first, 1);
          }
        }
      }

      Array1dO<int> addReferences(const PfaffianCorrelator& corr)
      {
        const int n = corr.key.npoint.size();
        if (!n || corr.endpoints.size() != n || !corr.terms.empty() || keys.exist(corr.key))
          throw std::invalid_argument("Invalid or duplicate factored correlator");
        keys.insert(corr.key, 1);
        Array1dO<int> counts(n);
        for (int i = n; i >= 1; --i)
        {
          const auto& e = corr.endpoints[i-1];
          const auto it = ids.find(e.get());
          if (it == ids.end() || e->point != i || e->key != corr.key.npoint[i])
            throw std::invalid_argument("Wrong Pfaffian endpoint reference");
          referenced.insert(it->second);
          counts[i] = charges[it->second] + (i == n ? 0 : counts[i+1]);
        }
        return counts;
      }

      Array1dO<int> add(const PfaffianCorrelator& corr)
      {
        const int points = corr.key.npoint.size();
        if (!points || corr.terms.empty() || corr.terms.size() > INT_MAX ||
            !corr.endpoints.empty() || keys.exist(corr.key))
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
        if (referenced.size() != map.endpoints.size())
          throw std::invalid_argument("Unused Pfaffian endpoints");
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

  std::size_t CorrPfaffianMap_t::factorCount() const
  {
    std::size_t total = 0;
    for (const auto& e : endpoints) total += e->factors.size();
    return total;
  }

  std::size_t PfaffianCorrelator::termCount() const
  {
    if (endpoints.empty()) return terms.size();
    std::size_t count = 1;
    for (const auto& e : endpoints)
    {
      if (!e || e->factors.empty() || count > std::numeric_limits<std::size_t>::max() / e->factors.size())
        throw std::invalid_argument("Invalid Pfaffian endpoint product size");
      count *= e->factors.size();
    }
    return count;
  }

  void forEachPfaffianTerm(const PfaffianCorrelator& corr,
                           const std::function<void(const PfaffianTerm&)>& visit)
  {
    if (corr.endpoints.empty())
    {
      for (const auto& term : corr.terms) visit(term);
      return;
    }
    PfaffianTerm term;
    auto& word = term.word;
    // Offset the local IDs, never the field slots. Keep the prefix while
    // varying later points. In particular do not sort by vertex or mass.
    const auto join = [&](auto&& self, std::size_t i, std::complex<double> weight) -> void {
      if (i == corr.endpoints.size())
      {
        term.weight = weight;
        if (!std::isfinite(std::abs(weight)))
          throw std::invalid_argument("Nonfinite joined Pfaffian coefficient");
        term.pairing = compilePfaffianPairing(pfaffianFlavorWord(word));
        visit(term);
        return;
      }
      const auto fields = word.prod.size();
      const int offset = int(word.vertices.size());
      for (const auto& factor : corr.endpoints[i]->factors)
      {
        if (factor.word.prod.size() > INT_MAX - fields)
          throw std::invalid_argument("Too many joined Pfaffian fields");
        for (const auto& [id, vertex] : factor.word.vertices)
          word.vertices.emplace(offset + id, vertex);
        for (auto field : factor.word.prod)
        {
          field.quark_num.hadron_num += offset;
          word.prod.push_back(field);
        }
        self(self, i + 1, i == 0 ? factor.weight : weight * factor.weight);
        word.prod.resize(fields);
        word.vertices.erase(word.vertices.upper_bound(offset), word.vertices.end());
      }
    };
    join(join, 0, 1.);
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
    if (header.version == CorrPfaffianEndpointVersion)
    {
      if (map.endpoints.empty() || map.endpoints.size() > INT_MAX)
        throw std::invalid_argument("Invalid Pfaffian endpoint count");
      for (const auto& e : map.endpoints) inventory.addEndpoint(e);
      for (const auto& corr : map.corrs)
      {
        inventory.addReferences(corr);
        corr.termCount();
      }
      inventory.checkCoefficients(map);
      write(bin, header);
      write(bin, int(map.endpoints.size()));
      for (const auto& e : map.endpoints)
      {
        write(bin, e->point);
        write(bin, e->key);
        write(bin, int(e->factors.size()));
        for (const auto& factor : e->factors)
        {
          writeWord(bin, factor.word);
          write(bin, factor.weight);
        }
      }
      for (const auto& corr : map.corrs)
      {
        write(bin, int(corr.endpoints.size()));
        for (const auto& e : corr.endpoints) write(bin, inventory.ids.at(e.get()));
      }
      write(bin, map.vertex_coeff_map);
      return;
    }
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
    map.endpoints.clear();
    map.vertex_coeff_map.clear();
    map.term_count = 0;
    Inventory inventory;
    if (map.header.version == CorrPfaffianEndpointVersion)
    {
      int n;
      read(bin, n);
      if (n <= 0) throw std::invalid_argument("Invalid Pfaffian endpoint count");
      for (int i = 0; i < n; ++i)
      {
        auto e = std::make_shared<PfaffianEndpoint>();
        read(bin, e->point);
        read(bin, e->key);
        int count;
        read(bin, count);
        if (count <= 0) throw std::invalid_argument("Invalid Pfaffian factor count");
        for (int j = 0; j < count; ++j)
        {
          auto& factor = e->factors.emplace_back();
          readWord(bin, factor.word);
          read(bin, factor.weight);
        }
        inventory.addEndpoint(e);
        map.endpoints.push_back(std::move(e));
      }
    }
    for (int i = 0; i < map.header.correlator_count; ++i)
    {
      auto& corr = map.corrs.emplace_back();
      if (map.header.version == CorrPfaffianEndpointVersion)
      {
        int points;
        read(bin, points);
        if (points <= 0 || points > map.endpoints.size())
          throw std::invalid_argument("Invalid Pfaffian endpoint list");
        for (int j = 0; j < points; ++j)
        {
          int id;
          read(bin, id);
          if (id < 0 || id >= map.endpoints.size())
            throw std::invalid_argument("Invalid Pfaffian endpoint index");
          const auto& e = map.endpoints[id];
          corr.key.npoint.push_back(e->key);
          corr.endpoints.push_back(e);
        }
        corr.counts = inventory.addReferences(corr);
        const auto count = corr.termCount();
        if (count > std::numeric_limits<std::size_t>::max() - map.term_count)
          throw std::invalid_argument("Pfaffian term count overflow");
        map.term_count += count;
        continue;
      }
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
