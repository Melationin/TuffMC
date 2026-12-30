#include "../codec.hpp"

#include <iostream>
#include <stdexcept>

using namespace tuff::servux;

static void check(bool ok) {
  if (!ok)
    throw std::runtime_error("Servux codec check failed");
}

int main() {
  for (unsigned i = 0; i < Count; ++i) {
    auto c = Channel(i);
    for (bool modern : {false, true}) {
      auto tag = Tag::makeCompound();
      tag.put("version", Tag::makeInt(channels[c].version(modern)));
      check(negotiate(c, Mode::Auto, tag) == modern);
      check(!negotiate(c, modern ? Mode::Legacy : Mode::Modern, tag));
      Writer wire;
      writeTag(wire, tag, modern);
      Reader reader(wire.data);
      check(readTag(reader, modern) == tag && reader.empty());
      if (modern) {
        Reader binary(wire.data);
        check(binary.i32() == int(wire.data.size()) - 4);
        check(tuff::nbt::parse(tuff::nbt::decompress(
                  binary.raw(binary.remaining()), 31)) == tag);
      }
    }
  }
  auto bad = Tag::makeCompound();
  bad.put("version", Tag::makeInt(999));
  check(!negotiate(Hud, Mode::Auto, bad));
  for (const Bytes &data :
       {Bytes{}, Bytes{0, 0, 0, 1, 10}, Bytes{0, 0, 0, 2, 31, 139}}) {
    Reader reader(data);
    bool rejected = false;
    try {
      readTag(reader, true);
    } catch (const std::exception &) {
      rejected = true;
    }
    check(rejected);
  }
  std::vector<std::int8_t> noise(1200000);
  std::uint32_t state = 1;
  for (auto &byte : noise) {
    state = state * 1664525u + 1013904223u;
    byte = std::int8_t(state >> 24);
  }
  auto large = Tag::makeCompound();
  large.put("payload", Tag::makeByteArray(std::move(noise)));
  for (bool modern : {false, true}) {
    Bytes joined;
    int total = 0, count = 0;
    split(Litematics, modern, large, 16777216, [&](Writer &&part) {
      check(part.data.size() <= 1048576);
      Reader r(part.data);
      check(r.varInt() == 11);
      if (!count++)
        total = r.varInt();
      auto slice = r.raw(r.remaining());
      joined.insert(joined.end(), slice.begin(), slice.end());
    });
    check(count == 2 && total == int(joined.size()));
    Reader r(joined);
    if (!modern) {
      check(r.varInt() == -1);
      check(tuff::nbt::readNetworkAny(r.raw(r.remaining())) == large);
    } else {
      check(r.i32() == total - 4);
      check(tuff::nbt::parse(tuff::nbt::decompress(r.raw(r.remaining()), 31)) ==
            large);
    }
    split(Structures, modern, large, 12, [](Writer &&) { check(false); });
  }
  std::cout << "Servux negotiation, NBT and multi-packet responses passed\n";
}
