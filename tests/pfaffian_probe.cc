#include "datalib/graph/corr_graph.h"
#include "datalib/graph/corr_pfaffian.h"

#include <complex>
#include <cstdlib>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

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

  void checkEndpoints(const CorrPfaffianMap_t& pion)
  {
    const auto& original = pion.corrs.front();
    const auto& term = original.terms.front();
    const auto& vertices = term.word.vertices;
    std::size_t visits = 0;
    forEachPfaffianTerm(original, [&](const PfaffianTerm& t) {
      ++visits;
      require(pfaffianFlavorWord(t.word) == "UdDu" && t.weight == term.weight &&
              t.pairing == term.pairing, "Expanded traversal changed the stored term");
    });
    require(visits == 1 && original.termCount() == 1 && pion.endpoints.empty(),
            "Wrong expanded traversal count");

    // Both keys use the same sink. Its second factor has two occurrences of
    // the same vertex, with occurrence 2 and its second slot appearing first.
    auto sink = std::make_shared<PfaffianEndpoint>();
    sink->point = 1;
    sink->key = original.key.npoint[1];
    auto& single = sink->factors.emplace_back();
    single.word.vertices.emplace(1, vertices.at(1));
    single.word.prod = {{true, 'u', {1, 1}}, {false, 'd', {1, 2}}};
    single.weight = term.weight;
    auto& pair = sink->factors.emplace_back();
    pair.word.vertices = {{1, vertices.at(1)}, {2, vertices.at(1)}};
    pair.word.prod = {{false, 's', {2, 2}}, {true, 's', {2, 1}},
                      {true, 'u', {1, 1}}, {false, 'd', {1, 2}}};
    pair.weight = {2, -1};

    auto source = std::make_shared<PfaffianEndpoint>();
    source->point = 2;
    source->key = original.key.npoint[2];
    auto& direct = source->factors.emplace_back();
    direct.word.vertices.emplace(1, vertices.at(2));
    direct.word.prod = {{true, 'd', {1, 1}}, {false, 'u', {1, 2}}};
    direct.weight = 1;
    auto& reversed = source->factors.emplace_back();
    reversed.word.vertices.emplace(1, vertices.at(2));
    reversed.word.prod = {{false, 'u', {1, 2}}, {true, 'd', {1, 1}}};
    reversed.weight = {0, 1};

    auto other = std::make_shared<PfaffianEndpoint>(*source);
    ++other->key.t_slice;
    other->factors.resize(1);
    other->factors[0].word.prod[1].flavor = 'd'; // zero after joining
    CorrPfaffianMap_t plan;
    plan.header = pion.header;
    plan.header.version = CorrPfaffianEndpointVersion;
    plan.vertex_coeff_map = pion.vertex_coeff_map;
    plan.endpoints = {sink, source, other};
    for (const auto& right : {source, other})
    {
      auto& corr = plan.corrs.emplace_back();
      corr.key.npoint.push_back(sink->key);
      corr.key.npoint.push_back(right->key);
      corr.endpoints = {sink, right};
    }

    const auto bytes = encode(plan);
    auto map = decode(bytes);
    require(map.header.version == 3 && map.header.correlator_count == 2 &&
            map.corrs.size() == 2 && map.endpoints.size() == 3 && map.factorCount() == 5 &&
            map.term_count == 6 && map.vertices.size() == 2 && map.vertex_coeff_map.size() == 2,
            "Wrong endpoint inventory");
    for (std::size_t i = 0; i < plan.endpoints.size(); ++i)
    {
      const auto& expected = *plan.endpoints[i];
      const auto& actual = *map.endpoints[i];
      require(actual.point == expected.point && actual.key == expected.key &&
              actual.factors.size() == expected.factors.size(), "Wrong endpoint metadata");
      for (std::size_t j = 0; j < expected.factors.size(); ++j)
      {
        const auto& a = actual.factors[j];
        const auto& b = expected.factors[j];
        require(a.weight == b.weight && a.word.vertices == b.word.vertices &&
                pfaffianFlavorWord(a.word) == pfaffianFlavorWord(b.word),
                "Changed local vertices, factor weight or fields");
      }
    }
    for (std::size_t i = 0; i < map.corrs.size(); ++i)
    {
      const auto& corr = map.corrs[i];
      require(corr.terms.empty() && corr.termCount() == (i ? 2 : 4) &&
              corr.key == plan.corrs[i].key && corr.counts.ref() == std::vector<int>({0, 0}) &&
              corr.endpoints.size() == 2 && corr.endpoints[0] == map.endpoints[0] &&
              corr.endpoints[1] == map.endpoints[i+1], "Lost shared endpoint references");
    }

    const std::vector<std::string> words = {"UdDu", "UduD", "sSUdDu", "sSUduD", "UdDd", "sSUdDd"};
    const std::vector<std::complex<double>> weights = {
        term.weight, {-0.75, -0.5}, {2, -1}, {1, 2}, term.weight, {2, -1}};
    visits = 0;
    for (const auto& corr : map.corrs)
      forEachPfaffianTerm(corr, [&](const PfaffianTerm& t) {
        const auto& word = words.at(visits);
        require(pfaffianFlavorWord(t.word) == word && t.weight == weights[visits] &&
                t.pairing == compilePfaffianPairing(word), "Wrong streamed term");
        const int last = word.size() == 4 ? 2 : 3;
        const bool reverse = word.back() == 'D';
        std::vector<std::pair<int, int>> bindings = {{1, 1}, {1, 2},
            {last, reverse ? 2 : 1}, {last, reverse ? 1 : 2}};
        if (last == 3) bindings.insert(bindings.begin(), {{2, 2}, {2, 1}});
        require(t.word.vertices.size() == std::size_t(last), "Wrong joined vertex count");
        for (int id = 1; id <= last; ++id)
          require(t.word.vertices.at(id) == vertices.at(id == last ? 2 : 1),
                  "Wrong joined vertex or point");
        for (std::size_t i = 0; i < bindings.size(); ++i)
        {
          const auto& loc = t.word.prod[i].quark_num;
          require(std::pair{loc.hadron_num, loc.slot_num} == bindings[i],
                  "Joining changed field order, occurrence ID or tensor slot");
        }
        ++visits;
      });
    require(visits == 6 && map.corrs[0].terms.empty() && map.corrs[1].terms.empty(),
            "Streamed traversal materialized or skipped terms");

    // The two consecutive reference vectors form a unique marker in this
    // fixture. Corrupt the first vector without shifting the coefficient table.
    const auto first = encode(std::vector<int>{0, 1});
    const auto refs = first + encode(std::vector<int>{0, 2});
    const auto pos = bytes.find(refs);
    require(pos != std::string::npos && pos == bytes.rfind(refs), "Wrong v3 reference layout");
    for (int id : {-1, 0, 2, 3}) // negative, wrong point, duplicate key, out of range
    {
      auto damaged = bytes;
      damaged.replace(pos, first.size(), encode(std::vector<int>{0, id}));
      rejects([&] { decode(damaged); });
    }
    rejects([&] { decode(bytes.substr(0, bytes.size() - 1)); });

    auto bad = plan;
    bad.header.version = 2;
    rejects([&] { encode(bad); });
    bad = pion;
    bad.corrs[0].endpoints = plan.corrs[0].endpoints;
    rejects([&] { encode(bad); });
    bad = plan;
    bad.corrs[0].terms.push_back(term);
    rejects([&] { encode(bad); });
    bad = plan;
    bad.corrs[0].endpoints[0] = std::make_shared<PfaffianEndpoint>(*sink);
    rejects([&] { encode(bad); });
    bad = plan;
    bad.corrs.pop_back(); // unreferenced endpoint
    rejects([&] { encode(bad); });
    bad = plan;
    bad.endpoints.push_back(std::make_shared<PfaffianEndpoint>(*source));
    rejects([&] { encode(bad); });

    // Change a factor while retaining valid pointer identity for the table.
    const auto invalidSink = [&](auto change) {
      auto copy = std::make_shared<PfaffianEndpoint>(*sink);
      change(copy->factors[0]);
      auto broken = plan;
      broken.endpoints[0] = copy;
      for (auto& corr : broken.corrs) corr.endpoints[0] = copy;
      rejects([&] { encode(broken); });
    };
    invalidSink([](auto& f) {
      auto vertex = f.word.vertices.extract(1);
      vertex.key() = 2;
      f.word.vertices.insert(std::move(vertex));
      for (auto& field : f.word.prod) field.quark_num.hadron_num = 2;
    });
    invalidSink([](auto& f) { f.word.prod[0].quark_num.slot_num = 2; });
    invalidSink([](auto& f) { f.word.vertices.at(1).second = 2; });
    invalidSink([](auto& f) { f.word.prod[0].conj = false; });
    invalidSink([](auto& f) { f.weight = std::numeric_limits<double>::infinity(); });

    BinaryBufferReader v2(encode(pion));
    read(v2, map);
    require(map.endpoints.empty() && map.corrs.size() == 1 && map.term_count == 1,
            "Reusing a reader retained stale v3 endpoints");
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
  checkEndpoints(map);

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
  bad = plan;
  bad.header.version = 4;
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
