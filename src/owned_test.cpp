// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

// Warning: coded with a stochastic parrot

#include <thread>

#include "board.hpp"
#include "gtest.hpp"
#include "location.hpp"
#include "object.hpp"

using namespace automat;
using testing::AnyOf;
using testing::ElementsAre;
using testing::IsEmpty;
using testing::UnorderedElementsAre;

namespace {

struct Thing : Object {
  Ptr<Object> OnClone() const override { return MAKE_PTR(Thing); }
};

struct Holder : Object {
  deque<Owned<Object>> held;
  Ptr<Object> OnClone() const override { return MAKE_PTR(Holder); }
};

Vec<Object*> OwnersOf(Object& object) {
  Vec<Object*> result;
  for (auto& owner : object.Owners()) result.push_back(owner.Get());
  return result;
}

Vec<Object*> LocationsOf(Object& object) {
  Vec<Object*> result;
  for (auto& location : object.Locations()) result.push_back(location.Get());
  return result;
}

TEST(OwnedTest, OwnersAreListedInInsertionOrder) {
  auto thing = MAKE_PTR(Thing);
  auto a = MAKE_PTR(Holder);
  auto b = MAKE_PTR(Holder);
  EXPECT_TRUE(OwnersOf(*thing).empty());
  a->held.emplace_back(*a, thing);
  b->held.emplace_back(*b, thing);
  EXPECT_EQ(OwnersOf(*thing), (Vec<Object*>{a.Get(), b.Get()}));
  a->held.clear();
  EXPECT_EQ(OwnersOf(*thing), (Vec<Object*>{b.Get()}));
  b->held.clear();
  EXPECT_TRUE(OwnersOf(*thing).empty());
}

TEST(OwnedTest, ReleaseAndResetUnlink) {
  auto thing = MAKE_PTR(Thing);
  auto holder = MAKE_PTR(Holder);
  Owned<Object> link(*holder, thing);
  EXPECT_EQ(OwnersOf(*thing), (Vec<Object*>{holder.Get()}));
  Ptr<Object> released = link.Release();
  EXPECT_EQ(released.Get(), thing.Get());
  EXPECT_FALSE(link);
  EXPECT_TRUE(OwnersOf(*thing).empty());
  link = thing;
  EXPECT_EQ(OwnersOf(*thing), (Vec<Object*>{holder.Get()}));
  link.Reset();
  EXPECT_TRUE(OwnersOf(*thing).empty());
}

TEST(OwnedTest, MovedLinksStayRegistered) {
  auto thing = MAKE_PTR(Thing);
  auto holder = MAKE_PTR(Holder);
  Vec<Owned<Object>> links;
  for (int i = 0; i < 3; ++i) links.emplace_back(*holder, thing);
  EXPECT_EQ(OwnersOf(*thing).size(), 3);
  links.erase(links.begin() + 1);
  EXPECT_EQ(OwnersOf(*thing).size(), 2);
  Owned<Object> moved = std::move(links[0]);
  EXPECT_FALSE(links[0]);
  EXPECT_EQ(OwnersOf(*thing).size(), 2);
  links.clear();
  EXPECT_EQ(OwnersOf(*thing), (Vec<Object*>{holder.Get()}));
  moved.Reset();
  EXPECT_TRUE(OwnersOf(*thing).empty());
}

TEST(OwnedTest, DyingOwnerIsSkipped) {
  auto thing = MAKE_PTR(Thing);
  auto holder = MAKE_PTR(Holder);
  holder->held.emplace_back(*holder, thing);
  Holder* holder_raw = holder.Get();
  thing->owners_lock.lock();
  std::thread dropper([&] { holder = nullptr; });
  while (holder_raw->owning_refs.load() != 0) std::this_thread::yield();
  EXPECT_NE(thing->owners, nullptr);
  EXPECT_FALSE(holder_raw->IncrementOwningRefsNonZero());
  thing->owners_lock.unlock();
  dropper.join();
  EXPECT_TRUE(OwnersOf(*thing).empty());
}

TEST(OwnedTest, LocationAndBoardLookups) {
  auto board = MAKE_PTR(Board);
  auto thing = MAKE_PTR(Thing);
  Location& loc = board->Insert(Ptr<Object>(thing));
  EXPECT_EQ(OwnersOf(*thing), (Vec<Object*>{&loc}));
  EXPECT_EQ(board->LocationOrNull(*thing), &loc);

  auto other = MAKE_PTR(Board);
  EXPECT_EQ(other->LocationOrNull(*thing), nullptr);
  Location& second = other->Insert(Ptr<Object>(thing));
  EXPECT_EQ(other->LocationOrNull(*thing), &second);

  Ptr<Location> extracted = board->Extract(loc);
  EXPECT_EQ(OwnersOf(*thing), (Vec<Object*>{&loc, &second}));
  EXPECT_EQ(board->LocationOrNull(*thing), nullptr);
  extracted = nullptr;
  EXPECT_EQ(OwnersOf(*thing), (Vec<Object*>{&second}));
}

TEST(OwnedTest, UnownedObjectHasNoLocations) {
  auto thing = MAKE_PTR(Thing);
  EXPECT_THAT(LocationsOf(*thing), IsEmpty());
  EXPECT_EQ(thing->AnyLocation(), nullptr);
  auto holder = MAKE_PTR(Holder);
  holder->held.emplace_back(*holder, thing);
  EXPECT_THAT(LocationsOf(*thing), IsEmpty());
  EXPECT_EQ(thing->AnyLocation(), nullptr);
}

TEST(OwnedTest, LocationOnOneBoard) {
  auto board = MAKE_PTR(Board);
  auto thing = MAKE_PTR(Thing);
  Location& loc = board->Insert(Ptr<Object>(thing));
  EXPECT_THAT(LocationsOf(*thing), ElementsAre(&loc));
  EXPECT_EQ(thing->AnyLocation(), &loc);
}

TEST(OwnedTest, LocationsOnSeveralBoards) {
  auto a = MAKE_PTR(Board);
  auto b = MAKE_PTR(Board);
  auto c = MAKE_PTR(Board);
  auto thing = MAKE_PTR(Thing);
  Location& in_a = a->Insert(Ptr<Object>(thing));
  Location& in_b = b->Insert(Ptr<Object>(thing));
  Location& in_c = c->Insert(Ptr<Object>(thing));
  EXPECT_THAT(LocationsOf(*thing), UnorderedElementsAre(&in_a, &in_b, &in_c));
  EXPECT_THAT(thing->AnyLocation().Get(), AnyOf(&in_a, &in_b, &in_c));
}

TEST(OwnedTest, LocationsResolveThroughNestedContainers) {
  auto board = MAKE_PTR(Board);
  auto other = MAKE_PTR(Board);
  auto outer = MAKE_PTR(Holder);
  auto inner = MAKE_PTR(Holder);
  auto thing = MAKE_PTR(Thing);
  inner->held.emplace_back(*inner, thing);
  outer->held.emplace_back(*outer, inner);
  EXPECT_THAT(LocationsOf(*thing), IsEmpty());
  EXPECT_EQ(thing->AnyLocation(), nullptr);

  Location& outer_loc = board->Insert(Ptr<Object>(outer));
  EXPECT_THAT(LocationsOf(*thing), ElementsAre(&outer_loc));
  EXPECT_EQ(thing->AnyLocation(), &outer_loc);

  Location& thing_loc = other->Insert(Ptr<Object>(thing));
  EXPECT_THAT(LocationsOf(*thing), UnorderedElementsAre(&outer_loc, &thing_loc));

  inner->held.clear();
  EXPECT_THAT(LocationsOf(*thing), ElementsAre(&thing_loc));
  EXPECT_EQ(thing->AnyLocation(), &thing_loc);
}

TEST(OwnedTest, DiamondOwnershipListsEachLocationOnce) {
  auto board = MAKE_PTR(Board);
  auto top = MAKE_PTR(Holder);
  auto left = MAKE_PTR(Holder);
  auto right = MAKE_PTR(Holder);
  auto thing = MAKE_PTR(Thing);
  left->held.emplace_back(*left, thing);
  right->held.emplace_back(*right, thing);
  top->held.emplace_back(*top, left);
  top->held.emplace_back(*top, right);
  Location& top_loc = board->Insert(Ptr<Object>(top));
  EXPECT_THAT(LocationsOf(*thing), ElementsAre(&top_loc));
  EXPECT_EQ(thing->AnyLocation(), &top_loc);
}

TEST(OwnedTest, RepeatedOwnerListsLocationOnce) {
  auto board = MAKE_PTR(Board);
  auto holder = MAKE_PTR(Holder);
  auto thing = MAKE_PTR(Thing);
  holder->held.emplace_back(*holder, thing);
  holder->held.emplace_back(*holder, thing);
  Location& holder_loc = board->Insert(Ptr<Object>(holder));
  EXPECT_THAT(LocationsOf(*thing), ElementsAre(&holder_loc));
}

TEST(OwnedTest, OwnershipCycleIsWalkedOnce) {
  auto board = MAKE_PTR(Board);
  auto a = MAKE_PTR(Holder);
  auto b = MAKE_PTR(Holder);
  auto thing = MAKE_PTR(Thing);
  a->held.emplace_back(*a, thing);
  a->held.emplace_back(*a, b);
  b->held.emplace_back(*b, a);
  EXPECT_THAT(LocationsOf(*thing), IsEmpty());
  EXPECT_EQ(thing->AnyLocation(), nullptr);

  Location& b_loc = board->Insert(Ptr<Object>(b));
  EXPECT_THAT(LocationsOf(*thing), ElementsAre(&b_loc));
  EXPECT_EQ(thing->AnyLocation(), &b_loc);
  a->held.clear();
  b->held.clear();
}

TEST(OwnedTest, ExtractionAndDestructionUpdateLocations) {
  auto a = MAKE_PTR(Board);
  auto b = MAKE_PTR(Board);
  auto thing = MAKE_PTR(Thing);
  Location& in_a = a->Insert(Ptr<Object>(thing));
  Location& in_b = b->Insert(Ptr<Object>(thing));
  EXPECT_THAT(LocationsOf(*thing), UnorderedElementsAre(&in_a, &in_b));

  Ptr<Location> extracted = a->Extract(in_a);
  EXPECT_THAT(LocationsOf(*thing), UnorderedElementsAre(&in_a, &in_b));
  extracted = nullptr;
  EXPECT_THAT(LocationsOf(*thing), ElementsAre(&in_b));
  EXPECT_EQ(thing->AnyLocation(), &in_b);

  Ptr<Object> taken = in_b.Take();
  EXPECT_THAT(LocationsOf(*thing), IsEmpty());
  EXPECT_EQ(thing->AnyLocation(), nullptr);
}

}  // namespace
