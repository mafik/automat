// SPDX-FileCopyrightText: Copyright 2026 Automat Authors
// SPDX-License-Identifier: MIT

// Warning: coded with a stochastic parrot

#include "container.hpp"

#include <rapidjson/document.h>

#include "argument.hpp"
#include "board.hpp"
#include "gtest.hpp"
#include "location.hpp"
#include "object.hpp"
#include "status.hpp"

using namespace automat;
using testing::ElementsAre;
using testing::IsEmpty;
using testing::UnorderedElementsAre;

namespace {

struct Thing : Object {
  Ptr<Object> OnClone() const override { return MAKE_PTR(Thing); }
};

struct Box : Object {
  Str text;

  DEF_INTERFACE(Box, Container, contents, "Contents")
  DEF_END(contents);

  DEF_INTERFACE(Box, ObjectArgument<Object>, link, "Link")
  DEF_END(link);

  DEF_INTERFACE(Box, ObjectArgument<Object>, external, "External")
  DEF_END(external);

  INTERFACES(contents_tbl, link_tbl, external_tbl);

  std::string GetText() const override { return text; }
  void SetText(std::string_view value) override { text = value; }

  Ptr<Object> OnClone() const override {
    auto clone = MAKE_PTR(Box);
    clone->text = text;
    return clone;
  }
};

struct Shelf : Object {
  Owned<Object> item{*this};

  DEF_INTERFACE(Shelf, Container, shelf, "Shelf")
  LoopControl OnEach(FnRef<LoopControl(Object&)> cb) {
    if (!obj->item) return LoopControl::Continue;
    return cb(*obj->item);
  }
  Ptr<Object> OnExtract(Object& child) {
    if (obj->item.Get() != &child) return nullptr;
    return obj->item.Release();
  }
  DEF_END(shelf);

  INTERFACES(shelf_tbl);

  Ptr<Object> OnClone() const override { return MAKE_PTR(Shelf); }
};

struct PlainShelf : Object {
  Owned<Object> item{*this};

  Ptr<Object> OnClone() const override { return MAKE_PTR(PlainShelf); }
};

static_assert(sizeof(Shelf) == sizeof(PlainShelf));

struct ShelfWithoutEach : Object {
  Owned<Object> item{*this};

  DEF_INTERFACE(ShelfWithoutEach, Container, shelf, "Shelf")
  Ptr<Object> OnExtract(Object& child) {
    if (obj->item.Get() != &child) return nullptr;
    return obj->item.Release();
  }
  DEF_END(shelf);

  INTERFACES(shelf_tbl);

  Ptr<Object> OnClone() const override { return MAKE_PTR(ShelfWithoutEach); }
};

Vec<Object*> ItemsOf(Container container) {
  Vec<Object*> result;
  container.Each([&](Object& item) {
    result.push_back(&item);
    return LoopControl::Continue;
  });
  return result;
}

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

Object* LinkTarget(Box& box) { return box.link->Find().object_ptr; }

Object* ExternalTarget(Box& box) { return box.external->Find().object_ptr; }

Box& OnlyBoxIn(Box& box) {
  auto items = ItemsOf(box.contents.Bind());
  EXPECT_EQ(items.size(), 1);
  return dynamic_cast<Box&>(*items.at(0));
}

Ptr<Object> MakeObjectOfType(StrView type) {
  Ptr<Object> candidates[] = {MAKE_PTR(Box), MAKE_PTR(Thing), MAKE_PTR(Board)};
  for (auto& candidate : candidates) {
    if (candidate->Name() == type) return candidate;
  }
  return nullptr;
}

string_map<Ptr<Object>> LoadObjects(const char* json) {
  Status status;
  rapidjson::StringStream stream(json);
  ObjectDeserializer d(stream);
  {
    rapidjson::StringStream lookahead_stream(json);
    Deserializer lookahead(lookahead_stream);
    for (auto& key : ObjectView(lookahead, status)) {
      for (auto& field : ObjectView(lookahead, status)) {
        if (field == "type") {
          Str type;
          lookahead.Get(type, status);
          if (auto object = MakeObjectOfType(type)) d.RegisterObject(key, *object);
        } else {
          lookahead.Skip();
        }
      }
    }
  }
  for (auto& key : ObjectView(d, status)) {
    Object* object = d.LookupObject(key);
    if (object == nullptr) {
      d.Skip();
      continue;
    }
    for (auto& field : ObjectView(d, status)) {
      if (field == "type") {
        d.Skip();
      } else if (field == "links") {
        for (auto& arg_name : ObjectView(d, status)) {
          Str to_name;
          d.Get(to_name, status);
          auto from_arg = dyn_cast_if_present<Argument>(object->InterfaceFromName(arg_name));
          auto to_iface = d.LookupInterface(to_name);
          if (from_arg && to_iface.has_object()) from_arg.Connect(to_iface);
        }
      } else if (field == "containers") {
        for (auto& container_name : ObjectView(d, status)) {
          auto container =
              dyn_cast_if_present<Container>(object->InterfaceFromName(container_name));
          for (auto i : ArrayView(d, status)) {
            Str child_name;
            d.Get(child_name, status);
            auto* child = d.LookupObject(child_name);
            if (container && child) container.Insert(child->AcquirePtr());
          }
        }
      } else if (!object->DeserializeKey(d, field)) {
        d.Skip();
      }
    }
  }
  EXPECT_TRUE(OK(status)) << status.ToStr();
  return std::move(d.objects);
}

TEST(ContainerTest, InsertEachExtract) {
  auto box = MAKE_PTR(Box);
  auto a = MAKE_PTR(Thing);
  auto b = MAKE_PTR(Thing);
  auto c = MAKE_PTR(Thing);
  Container contents = box->contents.Bind();
  EXPECT_EQ(box->Find<Container>().table_ptr, &Box::contents_tbl);
  EXPECT_TRUE(Box::contents_tbl.has_default_state);
  EXPECT_TRUE(contents.CanInsert());
  EXPECT_TRUE(contents.Insert(a));
  EXPECT_TRUE(contents.Insert(b));
  EXPECT_TRUE(contents.Insert(c));
  EXPECT_THAT(ItemsOf(contents), ElementsAre(a.Get(), b.Get(), c.Get()));
  EXPECT_THAT(OwnersOf(*b), ElementsAre(box.Get()));

  Ptr<Object> extracted = contents.Extract(*b);
  EXPECT_EQ(extracted.Get(), b.Get());
  EXPECT_THAT(ItemsOf(contents), ElementsAre(a.Get(), c.Get()));
  EXPECT_THAT(OwnersOf(*b), IsEmpty());
  EXPECT_EQ(contents.Extract(*b), nullptr);
}

TEST(ContainerTest, EachStopsAtBreak) {
  auto box = MAKE_PTR(Box);
  auto a = MAKE_PTR(Thing);
  auto b = MAKE_PTR(Thing);
  box->contents->Insert(a);
  box->contents->Insert(b);
  Vec<Object*> visited;
  LoopControl result = box->contents->Each([&](Object& item) {
    visited.push_back(&item);
    return LoopControl::Break;
  });
  EXPECT_EQ(result, LoopControl::Break);
  EXPECT_THAT(visited, ElementsAre(a.Get()));
}

TEST(ContainerTest, ExtractInsideEach) {
  auto box = MAKE_PTR(Box);
  auto a = MAKE_PTR(Thing);
  auto b = MAKE_PTR(Thing);
  Container contents = box->contents.Bind();
  contents.Insert(a);
  contents.Insert(b);
  LoopControl result = contents.Each([&](Object& item) {
    EXPECT_EQ(contents.Extract(item).Get(), &item);
    return LoopControl::Continue;
  });
  EXPECT_EQ(result, LoopControl::Continue);
  EXPECT_THAT(ItemsOf(contents), IsEmpty());
  EXPECT_THAT(OwnersOf(*a), IsEmpty());
  EXPECT_THAT(OwnersOf(*b), IsEmpty());
}

TEST(ContainerTest, RejectsDuplicatesAndNull) {
  auto box = MAKE_PTR(Box);
  auto thing = MAKE_PTR(Thing);
  Container contents = box->contents.Bind();
  EXPECT_TRUE(contents.Insert(thing));
  EXPECT_FALSE(contents.Insert(thing));
  EXPECT_FALSE(contents.Insert(nullptr));
  EXPECT_THAT(ItemsOf(contents), ElementsAre(thing.Get()));
  EXPECT_THAT(OwnersOf(*thing), ElementsAre(box.Get()));
}

TEST(ContainerTest, LocationsResolveThroughContainers) {
  auto board = MAKE_PTR(Board);
  auto box = MAKE_PTR(Box);
  auto thing = MAKE_PTR(Thing);
  box->contents->Insert(thing);
  EXPECT_THAT(LocationsOf(*thing), IsEmpty());
  EXPECT_EQ(thing->AnyLocation(), nullptr);

  Location& loc = board->Insert(Ptr<Object>(box));
  EXPECT_THAT(LocationsOf(*thing), ElementsAre(&loc));
  EXPECT_EQ(thing->AnyLocation(), &loc);

  Ptr<Object> extracted = box->contents->Extract(*thing);
  EXPECT_THAT(OwnersOf(*thing), IsEmpty());
  EXPECT_THAT(LocationsOf(*thing), IsEmpty());
  EXPECT_EQ(thing->AnyLocation(), nullptr);
}

TEST(ContainerTest, RejectsOwnershipCycles) {
  auto a = MAKE_PTR(Box);
  auto b = MAKE_PTR(Box);
  auto c = MAKE_PTR(Box);
  EXPECT_FALSE(a->contents->Insert(a));
  EXPECT_TRUE(a->contents->Insert(b));
  EXPECT_FALSE(b->contents->Insert(a));
  EXPECT_TRUE(b->contents->Insert(c));
  EXPECT_FALSE(c->contents->Insert(a));
  EXPECT_THAT(OwnersOf(*a), IsEmpty());
  EXPECT_THAT(ItemsOf(c->contents.Bind()), IsEmpty());
}

TEST(ContainerTest, RejectsOwnershipCycleThroughBoard) {
  auto board = MAKE_PTR(Board);
  auto box = MAKE_PTR(Box);
  Location& loc = board->Insert(Ptr<Object>(box));
  EXPECT_FALSE(box->contents->Insert(board));
  EXPECT_FALSE(box->contents->Insert(loc.AcquirePtr()));
  EXPECT_THAT(ItemsOf(box->contents.Bind()), IsEmpty());
}

TEST(ContainerTest, CustomContainerHasNoDefaultState) {
  auto shelf = MAKE_PTR(Shelf);
  auto thing = MAKE_PTR(Thing);
  shelf->item = thing;
  EXPECT_FALSE(Shelf::shelf_tbl.has_default_state);
  Container container = shelf->Find<Container>();
  ASSERT_TRUE(container);
  EXPECT_FALSE(container.CanInsert());
  EXPECT_FALSE(container.Insert(MAKE_PTR(Thing)));
  EXPECT_THAT(ItemsOf(container), ElementsAre(thing.Get()));
  EXPECT_THAT(OwnersOf(*thing), ElementsAre(shelf.Get()));
  EXPECT_EQ(container.Extract(*thing).Get(), thing.Get());
  EXPECT_THAT(ItemsOf(container), IsEmpty());
  EXPECT_THAT(OwnersOf(*thing), IsEmpty());
}

TEST(ContainerTest, EachWithoutOnEachContinues) {
  auto shelf = MAKE_PTR(ShelfWithoutEach);
  shelf->item = MAKE_PTR(Thing);
  Container container = shelf->shelf.Bind();
  EXPECT_EQ(container.Each([](Object&) { return LoopControl::Break; }), LoopControl::Continue);
}

TEST(ContainerTest, CloneWithoutContainersCopiesOneObject) {
  auto thing = MAKE_PTR(Thing);
  Ptr<Object> copy = thing->Clone();
  ASSERT_TRUE(copy);
  EXPECT_NE(copy.Get(), thing.Get());
  EXPECT_NE(dynamic_cast<Thing*>(copy.Get()), nullptr);
  EXPECT_THAT(OwnersOf(*copy), IsEmpty());
}

TEST(ContainerTest, CloneCopiesHiddenChildAndRewiresLinks) {
  auto external = MAKE_PTR(Thing);
  auto a = MAKE_PTR(Box);
  auto b = MAKE_PTR(Box);
  b->text = "inner";
  a->contents->Insert(b);
  a->link->Connect(Interface(*b));
  b->external->Connect(Interface(*external));

  Ptr<Object> copy = a->Clone();
  auto& a2 = dynamic_cast<Box&>(*copy);
  Box& b2 = OnlyBoxIn(a2);
  EXPECT_NE(&b2, b.Get());
  EXPECT_EQ(b2.text, "inner");
  EXPECT_EQ(LinkTarget(a2), &b2);
  EXPECT_EQ(ExternalTarget(b2), external.Get());
  EXPECT_THAT(OwnersOf(b2), ElementsAre(&a2));

  EXPECT_THAT(ItemsOf(a->contents.Bind()), ElementsAre(b.Get()));
  EXPECT_EQ(LinkTarget(*a), b.Get());
  EXPECT_EQ(ExternalTarget(*b), external.Get());
  EXPECT_THAT(OwnersOf(*b), ElementsAre(a.Get()));
}

TEST(ContainerTest, NestedClonesShareOnePass) {
  auto external = MAKE_PTR(Thing);
  auto a = MAKE_PTR(Box);
  auto b = MAKE_PTR(Box);
  auto c = MAKE_PTR(Box);
  a->contents->Insert(b);
  b->contents->Insert(c);
  a->link->Connect(Interface(*c));
  b->link->Connect(Interface(*c));
  c->external->Connect(Interface(*external));

  Ptr<Object> copy = a->Clone();
  auto& a2 = dynamic_cast<Box&>(*copy);
  Box& b2 = OnlyBoxIn(a2);
  Box& c2 = OnlyBoxIn(b2);
  EXPECT_NE(&b2, b.Get());
  EXPECT_NE(&c2, c.Get());
  EXPECT_EQ(LinkTarget(a2), &c2);
  EXPECT_EQ(LinkTarget(b2), &c2);
  EXPECT_EQ(ExternalTarget(c2), external.Get());
  EXPECT_THAT(OwnersOf(c2), ElementsAre(&b2));
  EXPECT_EQ(LinkTarget(*a), c.Get());
  EXPECT_THAT(OwnersOf(*c), ElementsAre(b.Get()));
}

TEST(ContainerTest, SharedChildIsClonedOnce) {
  auto a = MAKE_PTR(Box);
  auto b = MAKE_PTR(Box);
  auto c = MAKE_PTR(Box);
  auto d = MAKE_PTR(Box);
  a->contents->Insert(b);
  a->contents->Insert(c);
  b->contents->Insert(d);
  c->contents->Insert(d);
  b->link->Connect(Interface(*d));
  c->link->Connect(Interface(*d));

  Ptr<Object> copy = a->Clone();
  auto& a2 = dynamic_cast<Box&>(*copy);
  auto a2_items = ItemsOf(a2.contents.Bind());
  ASSERT_EQ(a2_items.size(), 2);
  auto& b2 = dynamic_cast<Box&>(*a2_items[0]);
  auto& c2 = dynamic_cast<Box&>(*a2_items[1]);
  Box& d2 = OnlyBoxIn(b2);
  EXPECT_EQ(&OnlyBoxIn(c2), &d2);
  EXPECT_NE(&d2, d.Get());
  EXPECT_EQ(LinkTarget(b2), &d2);
  EXPECT_EQ(LinkTarget(c2), &d2);
  EXPECT_THAT(OwnersOf(d2), ElementsAre(&b2, &c2));
}

TEST(ContainerTest, ChildOfObjectOnBoardInContainerIsCloned) {
  auto outer = MAKE_PTR(Box);
  auto board = MAKE_PTR(Board);
  auto inner = MAKE_PTR(Box);
  auto leaf = MAKE_PTR(Box);
  leaf->text = "leaf";
  inner->contents->Insert(leaf);
  inner->link->Connect(Interface(*leaf));
  board->Insert(Ptr<Object>(inner));
  outer->contents->Insert(board);

  Ptr<Object> copy = outer->Clone();
  auto outer2_items = ItemsOf(dynamic_cast<Box&>(*copy).contents.Bind());
  ASSERT_EQ(outer2_items.size(), 1);
  auto& board2 = dynamic_cast<Board&>(*outer2_items[0]);
  EXPECT_NE(&board2, board.Get());
  ASSERT_EQ(board2.locations.size(), 1);
  auto& inner2 = dynamic_cast<Box&>(*board2.locations[0]->object);
  EXPECT_NE(&inner2, inner.Get());
  Box& leaf2 = OnlyBoxIn(inner2);
  EXPECT_NE(&leaf2, leaf.Get());
  EXPECT_EQ(leaf2.text, "leaf");
  EXPECT_EQ(LinkTarget(inner2), &leaf2);
  EXPECT_THAT(OwnersOf(leaf2), ElementsAre(&inner2));
  EXPECT_THAT(ItemsOf(inner->contents.Bind()), ElementsAre(leaf.Get()));
}

TEST(ContainerTest, HiddenChildSurvivesSaveAndLoad) {
  auto external = MAKE_PTR(Box);
  auto a = MAKE_PTR(Box);
  auto b = MAKE_PTR(Box);
  external->text = "external";
  a->text = "outer";
  b->text = "inner";
  a->contents->Insert(b);
  a->link->Connect(Interface(*b));
  b->external->Connect(Interface(*external));

  rapidjson::StringBuffer buffer;
  ObjectSerializer writer(buffer);
  writer.StartObject();
  writer.Serialize(*a);
  writer.EndObject();
  Str a_name = writer.ResolveName(*a);
  Str b_name = writer.ResolveName(*b);
  Str external_name = writer.ResolveName(*external);

  rapidjson::Document doc;
  doc.Parse(buffer.GetString());
  ASSERT_FALSE(doc.HasParseError());
  auto& a_entry = doc[a_name.c_str()];
  ASSERT_TRUE(a_entry.HasMember("containers"));
  ASSERT_TRUE(a_entry["containers"].HasMember("Contents"));
  auto& contents = a_entry["containers"]["Contents"];
  ASSERT_EQ(contents.Size(), 1);
  EXPECT_STREQ(contents[0].GetString(), b_name.c_str());
  EXPECT_TRUE(doc.HasMember(b_name.c_str()));

  auto loaded = LoadObjects(buffer.GetString());
  Ptr<Object> a2 = loaded.at(a_name);
  Ptr<Object> external2 = loaded.at(external_name);
  WeakPtr<Object> b2_weak = loaded.at(b_name)->AcquireWeakPtr();
  loaded.clear();

  Ptr<Object> b2 = b2_weak.Lock();
  ASSERT_TRUE(b2);
  auto& a2_box = dynamic_cast<Box&>(*a2);
  auto& b2_box = dynamic_cast<Box&>(*b2);
  EXPECT_THAT(ItemsOf(a2_box.contents.Bind()), ElementsAre(b2.Get()));
  EXPECT_THAT(OwnersOf(*b2), ElementsAre(a2.Get()));
  EXPECT_EQ(a2_box.text, "outer");
  EXPECT_EQ(b2_box.text, "inner");
  EXPECT_EQ(LinkTarget(a2_box), b2.Get());
  EXPECT_EQ(ExternalTarget(b2_box), external2.Get());
}

TEST(ContainerTest, ChildOnBoardAndInContainerLoadsAsOneObject) {
  auto board = MAKE_PTR(Board);
  auto box = MAKE_PTR(Box);
  auto shared = MAKE_PTR(Box);
  board->Insert(Ptr<Object>(box));
  board->Insert(Ptr<Object>(shared));
  box->contents->Insert(shared);

  rapidjson::StringBuffer buffer;
  ObjectSerializer writer(buffer);
  writer.StartObject();
  writer.Serialize(*board);
  writer.EndObject();
  Str board_name = writer.ResolveName(*board);
  Str box_name = writer.ResolveName(*box);
  Str shared_name = writer.ResolveName(*shared);

  auto loaded = LoadObjects(buffer.GetString());
  Ptr<Object> board2 = loaded.at(board_name);
  Ptr<Object> box2 = loaded.at(box_name);
  Ptr<Object> shared2 = loaded.at(shared_name);
  loaded.clear();

  Ptr<Location> location = dynamic_cast<Board&>(*board2).LocationOrNull(*shared2);
  ASSERT_TRUE(location);
  EXPECT_EQ(location->object.Get(), shared2.Get());
  EXPECT_THAT(ItemsOf(dynamic_cast<Box&>(*box2).contents.Bind()), ElementsAre(shared2.Get()));
  EXPECT_THAT(OwnersOf(*shared2), UnorderedElementsAre(location.Get(), box2.Get()));
}

}  // namespace
