#pragma once
// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

#include <ankerl/unordered_dense.h>

#include "log.hpp"
#include "vec.hpp"

namespace automat {

// Triplets are one of the very rare & prized "universal representations" of knowledge. Within a
// triplet store every entity, relation & type is represented as a triplet: (a, type, b). The `a`,
// `b` & `type` describe the "ends" of some relation & the kind of this relation. There are a few
// different formalizations but the most general one allows triplets to have an identity and to be
// repeated within triplet store (a simpler one allows another triplet to describe the number of
// copies).
//
// Because triplets can be the ends of other triplets, and can also be their types, this
// representation is extremely extensible & uniform. "Everything is a triplet" & "you can always
// describe something better by adding more triplets".
//
// Further extensions allow fuzzy knowledge to be encoded & processed in a consistent fashion.
//
// Blobs of data are typically associated with triplets and stored in some hash table on the side.
//
// Pros:
// - infinitely extensible
// - extremely uniform
// - very "surgical"
//
// Cons of this abstraction are:
// - slowness
// - high memory consumption
// - arbitrality of representation
// - hard to "constrain"
//
// The first two come from lack of a good, low-level implementation. Good low-level implementation
// (do not confuse with O(1) one - it must be competitive with arrays) might not be feasible as
// there are eight different queries that must be answered efficiently: xyz, xy?, x?z, ?yz, x??,
// ?y?, ??z, ???. Plus ability to add/remove triples.
//
// Nonetheless this structure might be useful for some cases:
// - data that is rarely changed but accessed frequently
// - serialization / deserialization
//
// Some open questions that might make it even more useful:
// - can it be "synchronized" efficiently?
//   => if so - then it could be used for replicating VM-world objects across machines
// - does it parallelize efficiently on multi-core machines?
//   => if so - then it could be used as a VM-level representation (rather than Arc-linked objects)
struct TripletStore {
  template <class K, class T>
  using map = ankerl::unordered_dense::map<K, T>;

  template <class K>
  using set = ankerl::unordered_dense::set<K>;

  int id_next = 1;
  Vec<int> id_free;
  int AllocId() {
    if (!id_free.empty()) {
      auto x = id_free.back();
      id_free.pop_back();
      return x;
    }
    return id_next++;
  }
  void FreeId(int id) {
    if (id == id_next - 1) {
      --id_next;
    } else {
      id_free.push_back(id);
    };
  }

  struct Triplet {
    int a, b, c;
  };
  struct Pair {
    int x, y;
  };
  struct IndexedTriplet : Triplet {
    int i_ab, i_ac, i_bc, i_a, i_b, i_c, i_any;
  };

  Vec<IndexedTriplet> store;  // may have gaps!

  map<Triplet, int> count_abc;  // simple counter
  map<Pair, Vec<int>> index_ab;
  map<Pair, Vec<int>> index_ac;
  map<Pair, Vec<int>> index_bc;
  map<int, Vec<int>> index_a;
  map<int, Vec<int>> index_b;
  map<int, Vec<int>> index_c;
  Vec<int> index_any;

  int Add(int a, int b, int c) {
    int id = AllocId();
#define RESIZE(v) \
  if (v.size() <= id) v.resize(id + 1);
    RESIZE(store);
#undef RESIZE
    ++count_abc[{a, b, c}];
    int i_ab = index_ab[{a, b}].Append(id);
    int i_ac = index_ac[{a, c}].Append(id);
    int i_bc = index_bc[{b, c}].Append(id);
    int i_a = index_a[a].Append(id);
    int i_b = index_b[b].Append(id);
    int i_c = index_c[c].Append(id);
    int i_any = index_any.Append(id);
    store[id] = {{a, b, c}, i_ab, i_ac, i_bc, i_a, i_b, i_c, i_any};
    return id;
  }

  void Remove(int id) {
    auto t = store[id];

#define REMOVE(kind, ...)                 \
  auto& kind = index_##kind[__VA_ARGS__]; \
  if (t.i_##kind + 1 != kind.size()) {    \
    int last = kind.back();               \
    kind[t.i_##kind] = last;              \
    store[last].i_##kind = t.i_##kind;    \
  }                                       \
  kind.pop_back();

    // REMOVE(abc)
    if (--count_abc[t] == 0) {
      count_abc.erase(t);
    }
    REMOVE(ab, {t.a, t.b})
    REMOVE(ac, {t.a, t.c})
    REMOVE(bc, {t.b, t.c})
    REMOVE(a, t.a)
    REMOVE(b, t.b)
    REMOVE(c, t.c)
    // REMOVE(any)
    if (t.i_any + 1 != index_any.size()) {
      int last = index_any.back();
      index_any[t.i_any] = last;
      store[last].i_any = t.i_any;
    }
    index_any.pop_back();
#undef REMOVE
    FreeId(id);
  }
};

inline void TripletDemo() {
  TripletStore store;

  int person = store.Add(0, 0, 0);
  int alice = store.Add(0, person, 0);
  int bob = store.Add(0, person, 0);

  int letter = store.Add(0, 0, 0);  // a letter instance
  int sends_something = store.Add(0, 0, 0);
  int sent_attachment = store.Add(0, 0, 0);

  int send_event = store.Add(alice, sends_something, bob);
  store.Add(send_event, sent_attachment, letter);

  for (int person : store.index_b[person]) {
    LOG << person << " is a person";
  }
}

}  // namespace automat