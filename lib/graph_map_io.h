// Internal MapObject binary codec shared by graph and Pfaffian plans.
#pragma once
#include "datalib/model/map_obj.h"

namespace Hadron {
  using namespace Datalib::Binary;
  using namespace Datalib::Model;

  template<typename K, typename V>
  inline void read(BinaryReader& bin, MapObject<K,V>& input)
  {
    input.clear();
    int count;
    read(bin, count);
    if (count < 0)
      throw BinaryReadException();
    for (int i = 0; i < count; ++i)
    {
      K key;
      V value;
      read(bin, key);
      read(bin, value);
      input.insert(key, value);
    }
    if (input.size() != static_cast<std::size_t>(count))
      throw BinaryReadException();
  }

  template<typename K, typename V>
  inline void write(BinaryWriter& bin, const MapObject<K,V>& input)
  {
    write(bin, static_cast<int>(input.size()));
    for (const auto& [key, value] : input)
    {
      write(bin, key);
      write(bin, value);
    }
  }
}
