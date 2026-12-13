#include "reference_model.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "../support/replay_fixture.h"
#include "workload_stream.h"

namespace lsmkv::test {
namespace {

TEST(ReferenceModelTest, EmptyAndEmptyBatchKeepInitialState) {
  ReferenceModel model;
  EXPECT_EQ(model.Get("missing"), nullptr);
  EXPECT_TRUE(model.Known().empty());
  EXPECT_EQ(model.Sequence(), 0U);
  model.Apply({});
  EXPECT_EQ(model.Get("missing"), nullptr);
  EXPECT_TRUE(model.Known().empty());
  EXPECT_EQ(model.Sequence(), 0U);
}

TEST(ReferenceModelTest, SinglePutOverwriteAndDelete) {
  ReferenceModel model;
  model.ApplyOne({true, "key", "first"});
  ASSERT_NE(model.Get("key"), nullptr);
  EXPECT_EQ(*model.Get("key"), "first");
  EXPECT_EQ(model.Sequence(), 1U);
  model.ApplyOne({true, "key", "second"});
  ASSERT_NE(model.Get("key"), nullptr);
  EXPECT_EQ(*model.Get("key"), "second");
  EXPECT_EQ(model.Sequence(), 2U);
  model.ApplyOne({false, "key", {}});
  EXPECT_EQ(model.Get("key"), nullptr);
  EXPECT_EQ(model.Known().count("key"), 1U);
  EXPECT_EQ(model.Sequence(), 3U);
}

TEST(ReferenceModelTest, AbsentDeleteIsCountedAndEmptyValueIsPresent) {
  ReferenceModel model;
  model.ApplyOne({false, "absent", {}});
  EXPECT_EQ(model.Get("absent"), nullptr);
  EXPECT_EQ(model.Known().count("absent"), 1U);
  EXPECT_EQ(model.Sequence(), 1U);
  model.ApplyOne({true, "", ""});
  ASSERT_NE(model.Get(""), nullptr);
  EXPECT_TRUE(model.Get("")->empty());
  EXPECT_EQ(model.Get("other"), nullptr);
  model.ApplyOne({false, "", {}});
  EXPECT_EQ(model.Get(""), nullptr);
  EXPECT_EQ(model.Sequence(), 3U);
}

TEST(ReferenceModelTest, UnsignedOrderingIncludesBinaryPrefixes) {
  ReferenceModel model;
  const std::string nul(1, '\0');
  const std::string nul_high("\0\xff", 2);
  const std::string high(1, '\x80');
  const std::string last(1, '\xff');
  model.Apply({{true, last, "last"},
               {true, high, "high"},
               {true, nul_high, "extension"},
               {true, std::string(1, '\x7f'), "middle"},
               {true, nul, "prefix"},
               {true, "", "empty"}});
  const std::vector<std::string> expected{
      "", nul, nul_high, std::string(1, '\x7f'), high, last};
  const std::vector<std::string> observed(model.Known().begin(),
                                          model.Known().end());
  EXPECT_EQ(observed, expected);
  ASSERT_NE(model.Get(nul_high), nullptr);
  EXPECT_EQ(*model.Get(nul_high), "extension");
  EXPECT_EQ(model.Sequence(), 6U);
}

TEST(ReferenceModelTest, OrderedBatchRetainsLastMutationOnRepeatedKeys) {
  ReferenceModel model;
  model.Apply({{true, "key", "first"},
               {false, "key", {}},
               {true, "other", "keep"},
               {true, "key", "last"},
               {false, "missing", {}}});
  ASSERT_NE(model.Get("key"), nullptr);
  EXPECT_EQ(*model.Get("key"), "last");
  ASSERT_NE(model.Get("other"), nullptr);
  EXPECT_EQ(*model.Get("other"), "keep");
  EXPECT_EQ(model.Get("missing"), nullptr);
  EXPECT_EQ(model.Sequence(), 5U);
  model.Apply({});
  EXPECT_EQ(model.Sequence(), 5U);
  EXPECT_EQ(model.Known().size(), 3U);
}

TEST(ReferenceModelTest, OwnsBinaryDataAfterCallerChangesInputs) {
  ReferenceModel model;
  Mutation input{true, std::string("k\0\xfe", 3), std::string("v\0\x80", 3)};
  model.ApplyOne(input);
  input.key.assign("changed");
  input.value.clear();
  const std::string key("k\0\xfe", 3);
  const auto* value = model.Get(key);
  ASSERT_NE(value, nullptr);
  EXPECT_EQ(*value, std::string("v\0\x80", 3));
  EXPECT_EQ(model.Known().count(key), 1U);
  EXPECT_EQ(model.Get("changed"), nullptr);
}

TEST(ReferenceModelTest, ReplayFixtureDistinguishesAcknowledgedBatchOrder) {
  const auto plan = crash::Plan(false);
  ReferenceModel ordered;
  ordered.Apply(plan[0].mutations);
  ordered.Apply(plan[1].mutations);
  ReferenceModel swapped;
  swapped.Apply(plan[1].mutations);
  swapped.Apply(plan[0].mutations);
  EXPECT_EQ(ordered.Sequence(), 8U);
  EXPECT_EQ(swapped.Sequence(), 8U);
  ASSERT_NE(ordered.Get("order"), nullptr);
  ASSERT_NE(swapped.Get("order"), nullptr);
  EXPECT_EQ(*ordered.Get("order"), "second");
  EXPECT_EQ(*swapped.Get("order"), "first");
  EXPECT_EQ(ordered.Get("delete-order"), nullptr);
  ASSERT_NE(swapped.Get("delete-order"), nullptr);
  EXPECT_EQ(*swapped.Get("delete-order"), "first");

  ordered.Apply(plan[2].mutations);
  ASSERT_NE(ordered.Get("sync-marker"), nullptr);
  EXPECT_EQ(*ordered.Get("sync-marker"), std::string("s\0\xfe", 3));
  EXPECT_EQ(ordered.Get("erase"), nullptr);
  ASSERT_NE(ordered.Get("empty"), nullptr);
  EXPECT_TRUE(ordered.Get("empty")->empty());
  EXPECT_EQ(ordered.Get("never-submitted"), nullptr);
  EXPECT_EQ(ordered.Sequence(), 12U);
}

TEST(WorkloadStreamTest, FixedSeedPrefixSurvivesDifferentLimits) {
  constexpr std::uint64_t seed = 110306;
  constexpr std::size_t prefix_length = 4096;
  WorkloadStream short_run(seed, prefix_length);
  WorkloadStream long_run(seed, prefix_length + 1);
  GeneratedOperation a;
  GeneratedOperation b;
  for (std::size_t i = 0; i < prefix_length; ++i) {
    SCOPED_TRACE(i);
    ASSERT_TRUE(short_run.Next(a));
    ASSERT_TRUE(long_run.Next(b));
    EXPECT_EQ(a.kind, b.kind);
    EXPECT_EQ(a.key, b.key);
    ASSERT_EQ(a.mutations.size(), b.mutations.size());
    for (std::size_t j = 0; j < a.mutations.size(); ++j) {
      SCOPED_TRACE(j);
      EXPECT_EQ(a.mutations[j].put, b.mutations[j].put);
      EXPECT_EQ(a.mutations[j].key, b.mutations[j].key);
      EXPECT_EQ(a.mutations[j].value, b.mutations[j].value);
    }
  }
  EXPECT_FALSE(short_run.Next(a));
  EXPECT_TRUE(long_run.Next(b));
  EXPECT_FALSE(long_run.Next(b));
}

}  // namespace
}  // namespace lsmkv::test
