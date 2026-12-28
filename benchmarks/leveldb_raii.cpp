// Client using only public LevelDB headers. Every run writes to a fresh
// directory.
#include <leveldb/env.h>
#include <leveldb/filter_policy.h>
#include <leveldb/table.h>
#include <leveldb/table_builder.h>

#include <cassert>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <type_traits>

using namespace leveldb;

class Sink : public WritableFile {
public:
  explicit Sink(bool fail) : fail_(fail) {}
  Status Append(const Slice &s) override {
    assert(!closed);
    if (fail_ && ++calls_ == 3)
      return Status::IOError("probe append");
    data.append(s.data(), s.size());
    return Status::OK();
  }
  Status Flush() override {
    assert(!closed);
    return Status::OK();
  }
  Status Close() override {
    assert(!closed);
    closed = true;
    return Status::OK();
  }
  Status Sync() override {
    assert(!closed);
    return Status::OK();
  }
  std::string data;
  bool closed = false;

private:
  bool fail_;
  int calls_ = 0;
};

std::string key(int i) { return std::to_string(100000 + i); }
std::string value(int i) {
  return std::string(20 + i % 67, char(i % 127)) + key(i);
}

void verify(const std::string &name, const Options &options, int entries) {
  uint64_t size = 0;
  assert(options.env->GetFileSize(name, &size).ok());
  RandomAccessFile *input = nullptr;
  assert(options.env->NewRandomAccessFile(name, &input).ok());
  std::unique_ptr<RandomAccessFile> file(input);
  Table *t = nullptr;
  assert(Table::Open(options, file.get(), size, &t).ok());
  std::unique_ptr<Table> table(t);
  ReadOptions read;
  read.verify_checksums = true;
  std::unique_ptr<Iterator> it(table->NewIterator(read));
  it->SeekToFirst();
  for (int i = 0; i < entries; ++i) {
    assert(it->Valid() && it->key() == key(i) && it->value() == value(i));
    it->Next();
  }
  assert(!it->Valid() && it->status().ok());
  for (int i = 0; i < entries; i += 19) {
    it->Seek(key(i));
    assert(it->Valid() && it->key() == key(i) && it->value() == value(i));
  }
  it->SeekToLast();
  for (int i = entries - 1; i >= 0; --i) {
    assert(it->Valid() && it->key() == key(i) && it->value() == value(i));
    it->Prev();
  }
  assert(!it->Valid() && it->status().ok());
}

void run(bool filtered, const std::string &mode) {
  std::unique_ptr<const FilterPolicy> policy(filtered ? NewBloomFilterPolicy(10)
                                                      : nullptr);
  Options opt;
  opt.filter_policy = policy.get();
  opt.compression = kNoCompression;
  opt.block_size = 512;
  const std::string name = (filtered ? "bloom-" : "plain-") + mode + ".sst";
  Sink sink(mode == "error");
  int entries = 0;
  const int limit = mode == "empty" ? 0 : 1024;
  {
    TableBuilder builder(opt, &sink);
    while (entries < limit && builder.status().ok()) {
      if (entries == 31) {
        Options changed = opt;
        changed.block_size = 1024;
        assert(builder.ChangeOptions(changed).ok());
      }
      builder.Add(key(entries), value(entries));
      ++entries;
      if (entries % 71 == 0)
        builder.Flush();
    }
    assert(builder.NumEntries() == static_cast<uint64_t>(entries));
    const auto before = sink.data.size();
    if (mode == "abandon") {
      builder.Abandon();
      assert(builder.status().ok() && sink.data.size() == before && before > 0);
    } else {
      auto s = builder.Finish();
      if (mode == "error") {
        assert(s.IsIOError() && !builder.status().ok() && entries < limit);
      } else {
        assert(s.ok() && builder.FileSize() == sink.data.size());
      }
    }
    std::cout << name << " " << entries << " " << sink.data.size() << " "
              << builder.status().ToString() << "\n";
  }
  assert(!sink.closed);
  assert(sink.Close().ok());
  std::ofstream out(name, std::ios::binary);
  out << sink.data;
  out.close();
  assert(out.good());
  if (mode == "finish" || mode == "empty")
    verify(name, opt, entries);
}

int main() {
  static_assert(!std::is_copy_constructible<TableBuilder>::value &&
                    !std::is_copy_assignable<TableBuilder>::value &&
                    !std::is_move_constructible<TableBuilder>::value &&
                    !std::is_move_assignable<TableBuilder>::value &&
                    std::is_nothrow_destructible<TableBuilder>::value,
                "owner traits");
  std::cout << "TableBuilder size=" << sizeof(TableBuilder)
            << " alignment=" << alignof(TableBuilder) << " standard_layout="
            << std::is_standard_layout<TableBuilder>::value << "\n";
  for (bool filter : {false, true})
    for (auto mode : {"empty", "finish", "abandon", "error"})
      run(filter, mode);
}
