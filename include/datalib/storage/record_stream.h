#pragma once

#include <datalib/codec/binary.h>
#include <cstddef>
#include <memory>
#include <string>

namespace Datalib::Storage
{
  // Sequential read of one serialized legacy FILEDB value. Use the regular
  // binary codecs, then call finish() before accepting the decoded data.
  class RecordStream final : public Binary::BinaryReader
  {
  public:
    RecordStream(const std::string& filename, const std::string& serializedKey);
    ~RecordStream() override;
    bool found() const;
    std::size_t size() const; // serialized length, including any DataLib CRC
    void finish();
    Util::n_uint32_t getChecksum() const override { return checksum; }

  protected:
    Util::n_uint32_t& setChecksum() override { return checksum; }
    std::istream& getIstream() override;

  private:
    struct Buffer;
    std::unique_ptr<Buffer> buffer;
    Util::n_uint32_t checksum = 0;
  };
}
