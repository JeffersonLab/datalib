#include <datalib/storage/record_stream.h>
#include <ffdb_db.h>

#include <stdlib.h>
#include <unistd.h>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

namespace
{
  namespace fs = std::filesystem;
  namespace Codec = Datalib::Binary;
  using Datalib::Storage::RecordStream;

  void require(bool ok, const char* message)
  {
    if (!ok) throw std::runtime_error(message);
  }

  struct Scratch
  {
    fs::path directory;
    Scratch()
    {
      auto pattern = (fs::temp_directory_path() / "record-stream-XXXXXX").string();
      require(::mkdtemp(pattern.data()) != nullptr,"Cannot create test directory");
      directory = pattern;
    }
    ~Scratch()
    {
      std::error_code error;
      fs::remove_all(directory,error);
    }
  };

  // Exercise binary keys, including embedded zero bytes.
  std::string key(int index)
  {
    Codec::BinaryBufferWriter out;
    Codec::write(out,index);
    return out.str();
  }

  void writeRecords(const std::string& path, const std::vector<double>& values)
  {
    FFDB_HASHINFO options{};
    options.bsize = 8192;
    options.nbuckets = 32;
    const auto close = [](FFDB_DB* db) { db->close(db); };
    std::unique_ptr<FFDB_DB,decltype(close)> db(
      ffdb_dbopen(path.c_str(),O_CREAT|O_EXCL|O_RDWR,0600,&options),close);
    require(bool(db),"Cannot create FILEDB fixture");
    for (int i = 0; i < 4; ++i)
    {
      Codec::BinaryBufferWriter writer;
      writer.writeArray(reinterpret_cast<const char*>(values.data()),sizeof(double),values.size());
      // A historical value, a checked value, a wrong CRC, a truncated CRC.
      unsigned int checksum = writer.getChecksum();
      if (i == 1 || i == 2) Codec::write(writer,checksum + (i == 2));
      if (i == 3) Codec::write(writer,'x');
      auto bytes = writer.str();
      auto id = key(i);
      FFDB_DBT k{id.data(),static_cast<long>(id.size())};
      FFDB_DBT v{bytes.data(),static_cast<long>(bytes.size())};
      require(db->put(db.get(),&k,&v,0) == 0,"Cannot write test record");
    }
    auto* handle = db.release();
    require(handle->close(handle) == 0,"Cannot finalize FILEDB fixture");
  }

  bool rejected(RecordStream& stream)
  {
    try { stream.finish(); }
    catch (const std::runtime_error&) { return true; }
    return false;
  }
}

int main()
{
  try
  {
    Scratch scratch;
    const auto path = (scratch.directory / "sample.sdb").string();
    std::vector<double> values(10007);
    for (std::size_t i = 0; i < values.size(); ++i) values[i] = i+0.125;
    writeRecords(path,values);

    for (int i = 0; i < 4; ++i)
    {
      RecordStream stream(path,key(i));
      require(stream.found(),"Stream missed a key");
      const auto trailer = i == 0 ? 0 : i == 3 ? 1 : 4;
      require(stream.size() == values.size()*sizeof(double)+trailer,"Wrong record size");
      // Read across several page boundaries in two uneven chunks.
      std::vector<double> got(values.size());
      stream.readArray(reinterpret_cast<char*>(got.data()),sizeof(double),1037);
      stream.readArray(reinterpret_cast<char*>(got.data()+1037),sizeof(double),got.size()-1037);
      require(got == values,"Incorrect streamed payload");
      if (i < 2) stream.finish();
      else require(rejected(stream),"Malformed trailer accepted");
    }
    RecordStream missing(path,key(4));
    require(!missing.found() && rejected(missing),"Missing key accepted");
    RecordStream partial(path,key(1));
    double first;
    Codec::read(partial,first);
    require(first == values.front() && rejected(partial),"Partial read accepted");
  }
  catch (const std::exception& e)
  {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
