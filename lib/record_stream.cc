#include <datalib/storage/record_stream.h>

#include <algorithm>
#include <cstring>
#include <istream>
#include <stdexcept>
#include <streambuf>

#ifdef DATALIB_BUNDLED_STREAM
#include <fcntl.h>
// The public FILEDB get operation allocates the complete record. Keep the
// bundled filehash page interface confined to this translation unit.
extern "C" {
#include <ffdb_db.h>
#include <ffdb_page.h>
#include <ffdb_hash.h>
#include <ffdb_hash_func.h>
}
#endif

namespace Datalib::Storage
{
  struct RecordStream::Buffer final : std::streambuf
  {
    std::istream input{this};
    bool present = false;
    std::size_t length = 0, unread = 0;
    unsigned int expected = 0, crc = 0;

    std::size_t remaining() const
    {
      return unread + (gptr() ? std::size_t(egptr()-gptr()) : 0);
    }

#ifdef DATALIB_BUNDLED_STREAM
    struct Close
    {
      void operator()(FFDB_DB* db) const { db->close(db); }
    };
    struct Put
    {
      ffdb_htab_t* hash;
      void operator()(char* p) const { ffdb_put_page(hash,p,HASH_DATA_PAGE,0); }
    };
    std::unique_ptr<FFDB_DB,Close> db;
    ffdb_htab_t* hash = nullptr;
    std::unique_ptr<char,Put> page{nullptr,Put{nullptr}};
    pgno_t next = INVALID_PGNO;

    Buffer(const std::string& filename, const std::string& key)
    {
      FFDB_HASHINFO options{};
      options.bsize = 8192;
      options.nbuckets = 32;
      options.cachesize = 8ul << 20;
      db.reset(ffdb_dbopen(filename.c_str(),O_RDONLY,0400,&options));
      if (!db) throw std::runtime_error("Cannot open FILEDB for streaming: " + filename);
      hash = static_cast<ffdb_htab_t*>(db->internal);
      page.get_deleter().hash = hash;
      if (hash->hdr.bsize < int(BIG_PAGE_OVERHEAD+BIG_DATA_OVERHEAD) ||
          key.size() > FFDB_MAX_KEYSIZE(hash))
        throw std::runtime_error("Invalid FILEDB page or key size");

      // Same key lookup and version-dependent length layout as
      // _ffdb_hash_get and _ffdb_get_data in the bundled filehash.
      FFDB_DBT k{const_cast<char*>(key.data()),static_cast<long>(key.size())};
      ffdb_hent_t item{};
      item.seek_size = PAIRSIZE(&k,nullptr);
      item.bucket = _ffdb_call_hash(hash,k.data,k.size);
      if (ffdb_find_item(hash,&k,nullptr,&item) != 0)
        throw std::runtime_error("FILEDB key lookup failed");
      const auto keyPage = item.pgno;
      const auto keyIndex = item.pgndx;
      const auto status = item.status;
      ffdb_datap_t data{};
      const bool valid = status == ITEM_OK && item.data_off <= hash->hdr.bsize-sizeof(data);
      if (valid) std::memcpy(&data,static_cast<char*>(item.pagep)+item.data_off,sizeof(data));
      if (ffdb_release_item(hash,&item) != 0)
        throw std::runtime_error("Cannot release FILEDB key page");
      if (status == ITEM_NO_MORE) return;
      if (!valid) throw std::runtime_error("Invalid FILEDB data pointer");

      const bool large = hash->hdr.version > FFDB_VERSION_5;
      const auto offset = large ? GET_PGOFFSET(data.offset) : data.offset;
      length = large ? REAL_DATA_LEN(data.len,data.offset) : data.len;
      unread = length;
      expected = data.chksum;
      next = data.first;
      load();
      if (offset < BIG_PAGE_OVERHEAD || offset > hash->hdr.bsize-BIG_DATA_OVERHEAD ||
          NUM_ENT(page.get()) == 0)
        throw std::runtime_error("Invalid FILEDB record offset");
      ffdb_data_header_t header{};
      std::memcpy(&header,page.get()+offset,sizeof(header));
      const std::size_t n = large ? REAL_DATA_LEN(header.len,header.status) : header.len;
      const auto state = large ? GET_STATUS(header.status) : header.status;
      if (n != length || state != static_cast<pgno_t>(hash->data_valid_flag) ||
          header.key_page != keyPage || header.key_idx != keyIndex)
        throw std::runtime_error("Inconsistent FILEDB record header");
      expose(offset+sizeof(header));
      present = true;
    }

    void load()
    {
      if (next == INVALID_PGNO || next == 0)
        throw std::runtime_error("Incomplete FILEDB page chain");
      setg(nullptr,nullptr,nullptr);
      page.reset();
      pgno_t number;
      page.reset(static_cast<char*>(ffdb_get_page(hash,next,HASH_DATA_PAGE,0,&number)));
      if (!page || CURR_PGNO(page.get()) != next || TYPE(page.get()) != HASH_DATA_PAGE)
        throw std::runtime_error("Invalid FILEDB data page");
      next = NEXT_PGNO(page.get());
    }

    void expose(std::size_t offset)
    {
      const auto count = std::min(unread,hash->hdr.bsize-offset);
      char* p = page.get()+offset;
      crc = __ffdb_crc32_checksum(crc,reinterpret_cast<unsigned char*>(p),count);
      unread -= count;
      setg(p,p,p+count);
    }

    int_type underflow() override
    {
      if (!unread) return traits_type::eof();
      load();
      expose(BIG_PAGE_OVERHEAD);
      return traits_type::to_int_type(*gptr());
    }
#else
    Buffer(const std::string&, const std::string&)
    {
      throw std::runtime_error("Record streaming requires bundled FILEDB");
    }
#endif
  };

  RecordStream::RecordStream(const std::string& filename, const std::string& serializedKey)
    : buffer(std::make_unique<Buffer>(filename,serializedKey)) {}
  RecordStream::~RecordStream() = default;
  bool RecordStream::found() const { return buffer->present; }
  std::size_t RecordStream::size() const { return buffer->length; }
  std::istream& RecordStream::getIstream() { return buffer->input; }

  void RecordStream::finish()
  {
    if (!found() || fail()) throw std::runtime_error("Missing or unreadable FILEDB record");
    // Historical records may omit the DataLib CRC. FILEDB's independent
    // checksum always covers the entire serialized value including trailers.
    if (buffer->remaining() == sizeof(Util::n_uint32_t))
    {
      const auto payload = getChecksum();
      Util::n_uint32_t trailer;
      Binary::read(*this,trailer);
      if (trailer != payload) throw std::runtime_error("DataLib payload checksum mismatch");
    }
    if (buffer->remaining() != 0)
      throw std::runtime_error("Unexpected trailing bytes in FILEDB record");
    if (buffer->crc != buffer->expected)
      throw std::runtime_error("FILEDB record checksum mismatch");
  }
}
