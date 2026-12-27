#include "leveldb/db.h"
#include "leveldb/write_batch.h"
#include <array>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <memory>
#include <string>

namespace {
using namespace leveldb;
using std::string;
void require(bool ok, const string &error) {
  if (!ok) {
    std::cerr << error << '\n';
    std::exit(1);
  }
}
void check(const Status &status) { require(status.ok(), status.ToString()); }
string key(int i) { return std::to_string(10000000 + i); }
string value(int i, int generation) {
  return key(i) + string(1016, char('a' + (i + generation) % 26));
}
void write(DB *db, int first, int end, int generation) {
  WriteBatch batch;
  for (int i = first; i < end; ++i)
    batch.Put(key(i), value(i, generation));
  check(db->Write(WriteOptions(), &batch));
}
void verify(Iterator *it, bool original) {
  const int count = original ? 2048 : 3072;
  for (int i = 0; i < count; ++i) {
    require(it->Valid(), "early end at " + key(i));
    require(it->key() == key(i), "wrong key at " + key(i));
    require(it->value() == value(i, !original && i >= 1024),
            "wrong value at " + key(i));
    it->Next();
  }
  check(it->status());
  require(!it->Valid(), "unexpected extra rows");
}
void current(DB *db) {
  std::unique_ptr<Iterator> it(db->NewIterator(ReadOptions()));
  it->SeekToFirst();
  verify(it.get(), false);
}
const string bounds[] = {key(0),    key(256),  key(768),  key(1024), key(1536),
                         key(2048), key(2500), key(3072), key(4096)};
const Range ranges[] = {{bounds[0], bounds[7]}, {bounds[0], bounds[1]},
                        {bounds[1], bounds[2]}, {bounds[2], bounds[3]},
                        {bounds[3], bounds[4]}, {bounds[4], bounds[5]},
                        {bounds[5], bounds[6]}, {bounds[6], bounds[7]},
                        {bounds[7], bounds[8]}, {bounds[3], bounds[3]}};
using Sizes = std::array<uint64_t, sizeof(ranges) / sizeof(*ranges)>;
Sizes inspect(DB *db, const char *stage) {
  Sizes sizes{};
  db->GetApproximateSizes(ranges, sizes.size(), sizes.data());
  require(sizes.front() > 0 && sizes[8] == 0 && sizes[9] == 0,
          "unexpected size bounds");
  std::cout << stage;
  for (uint64_t size : sizes)
    std::cout << ',' << size;
  std::cout << '\n';
  return sizes;
}
int64_t ns(clockid_t clock) {
  timespec t{};
  require(clock_gettime(clock, &t) == 0, "clock_gettime failed");
  return t.tv_sec * INT64_C(1000000000) + t.tv_nsec;
}
uint64_t query(DB *db, int count) {
  uint64_t sum = 0;
  for (int i = 0; i < count; ++i) {
    uint64_t size = 0;
    db->GetApproximateSizes(&ranges[i % 8], 1, &size);
    sum += size;
  }
  return sum;
}
} // namespace

int main(int argc, char **argv) {
  require(argc == 3, "usage: DRIVER check|time DATABASE");
  Options options;
  options.create_if_missing = string(argv[1]) == "check";
  options.error_if_exists = options.create_if_missing;
  options.compression = kNoCompression;
  options.write_buffer_size = 8 << 20;
  options.max_file_size = 4 << 20;
  auto open = [&] {
    DB *handle = nullptr;
    check(DB::Open(options, argv[2], &handle));
    return std::unique_ptr<DB>(handle);
  };
  auto db = open();
  if (options.create_if_missing) {
    write(db.get(), 0, 2048, 0);
    db->CompactRange(nullptr,
                     nullptr); // Ensure the baseline contains SSTables.
    std::unique_ptr<Iterator> old(db->NewIterator(ReadOptions()));
    old->SeekToFirst();
    write(db.get(), 1024, 3072, 1);
    current(db.get());
    inspect(db.get(), "before");
    db->CompactRange(nullptr, nullptr);
    inspect(db.get(), "after");
    verify(old.get(), true);
    old.reset();
    current(db.get());
    db.reset();
    options.create_if_missing = false;
    options.error_if_exists = false;
    db = open();
    current(db.get());
    inspect(db.get(), "reopened");
    return 0;
  }
  require(string(argv[1]) == "time", "unknown mode");
  constexpr int count = 100000;
  uint64_t warmup = query(db.get(), 10000);
  const auto boot = ns(CLOCK_BOOTTIME);
  const auto start = ns(CLOCK_MONOTONIC);
  uint64_t sum = query(db.get(), count);
  const auto elapsed = ns(CLOCK_MONOTONIC) - start;
  const auto suspended = ns(CLOCK_BOOTTIME) - boot - elapsed > 1000000;
  require(warmup != 0 && sum == warmup * 10, "unexpected checksum");
  std::cout << count << ',' << elapsed << ',' << sum << ','
            << (suspended ? "interrupted" : "ok") << '\n';
}
