#include "datalib/graph/corr_graph.h"
#include "datalib/graph/corr_pfaffian.h"

#include <cstdlib>
#include <limits>
#include <stdexcept>

namespace
{
  using namespace Hadron;

  void require(bool ok, const char* diagnostic)
  {
    if (!ok) throw std::runtime_error(diagnostic);
  }

  template<class Operation>
  void rejects(Operation operation)
  {
    try { operation(); }
    catch (const std::exception&) { return; }
    throw std::runtime_error("Invalid Pfaffian data accepted");
  }

  template<class T>
  std::string encode(const T& value)
  {
    BinaryBufferWriter bin;
    write(bin, value);
    return bin.str();
  }

  CorrPfaffianMap_t decode(const std::string& bytes)
  {
    BinaryBufferReader bin(bytes);
    CorrPfaffianMap_t map;
    read(bin, map);
    require(bin.atEnd(), "Incomplete Pfaffian read");
    return map;
  }
}

int main()
{
  // Reuse the frozen pion key, two vertices and coefficients as test data.
  // No graph adjacency or Wick contractions appear in the Pfaffian stream.
  const char* src = std::getenv("srcdir");
  BinaryFileReader input(std::string(src ? src : ".") + "/tests/fixtures/graph-v4.bin");
  CorrGraphMap_t fixture;
  read(input, fixture);
  CorrPfaffianMap_t plan;
  plan.header.time_extent = 7;
  plan.header.boundary_sign = -1;
  plan.header.lattice_size = fixture.layout.latt_size;
  plan.header.decay_direction = fixture.layout.decay_dir;
  plan.header.ensemble = fixture.ensemble;
  plan.header.convert_ud_to_light = true;
  plan.vertex_coeff_map = fixture.vertex_coeff_map;
  auto& corr = plan.corrs.emplace_back();
  corr.key = fixture.corr_graph_map.begin()->first;
  auto& term = corr.terms.emplace_back();
  term.word.vertices = fixture.int_graph_list.at(0).vertices;
  term.word.prod = {{true, 'u', {1, 1}}, {false, 'd', {1, 2}},
                    {true, 'd', {2, 1}}, {false, 'u', {2, 2}}};
  term.weight = {-0.5, 0.75};
  term.pairing = compilePfaffianPairing("UdDu");
  const auto bytes = encode(plan);
  const auto map = decode(bytes);
  require(map.header.version == 2 && map.header.correlator_count == 1 &&
          map.header.convert_ud_to_light && map.corrs.size() == 1 && map.term_count == 1 &&
          map.vertices.size() == 2 && map.vertex_coeff_map.size() == 2,
          "Wrong Pfaffian header or inventory");
  require(map.corrs.front().key == corr.key &&
          map.corrs.front().counts.ref() == std::vector<int>({0, 0}), "Wrong key or counts");
  const auto& actual = map.corrs.front().terms.front();
  require(pfaffianFlavorWord(actual.word) == "UdDu" && actual.weight == term.weight &&
          actual.pairing.sign == 1 && actual.pairing.rows == std::vector<int>({1, 3}) &&
          actual.pairing.columns == std::vector<int>({0, 2}) &&
          actual.pairing.allowed_columns == std::vector<std::vector<int>>({{1}, {0}}),
          "Incorrect flavor mask, weight or sign");

  rejects([&] { decode(bytes.substr(0, bytes.size() - 1)); });
  auto corrupted = bytes;
  corrupted.at(0) = 'x';
  rejects([&] { decode(corrupted); });
  corrupted = bytes;
  const auto offset = corrupted.find(encode(term.pairing));
  require(offset != std::string::npos, "Pairing not serialized");
  corrupted.at(offset + encode(term.pairing).size() - 1) ^= 1;
  rejects([&] { decode(corrupted); });

  auto bad = plan;
  bad.corrs.push_back(corr);
  rejects([&] { encode(bad); });
  bad = plan;
  bad.corrs[0].terms[0].word.prod[0].quark_num.slot_num = 2;
  rejects([&] { encode(bad); });
  bad = plan;
  bad.corrs[0].terms[0].weight = std::numeric_limits<double>::infinity();
  rejects([&] { encode(bad); });
  plan.vertex_coeff_map.clear();
  rejects([&] { encode(plan); });
  plan.header.version = 1;
  const auto v1 = decode(encode(plan));
  require(v1.header.version == 1 && v1.vertices.size() == 2 && !v1.vertex_coeff_map.size(),
          "Wrong version-1 inventory");
  plan.header.version = 3;
  rejects([&] { encode(plan); });
}
