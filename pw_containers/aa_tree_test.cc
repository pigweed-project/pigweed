// Copyright 2026 The Pigweed Authors
//
// Licensed under the Apache License, Version 2.0 (the "License"); you may not
// use this file except in compliance with the License. You may obtain a copy of
// the License at
//
//     https://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
// WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
// License for the specific language governing permissions and limitations under
// the License.

#include "pw_containers/internal/aa_tree.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <random>

#include "pw_containers/internal/aa_tree_item.h"
#include "pw_unit_test/framework.h"

namespace pw::containers::internal::test {

// Test fixture friended by `GenericAATree` and `AATreeItem` to directly verify
// AA-tree level, balance, parent-pointer, `IsMapped`, and ordering invariants.
class AATreeTest : public ::testing::Test {
 protected:
  class TestItem : public AATree<size_t, TestItem>::Item {
   public:
    constexpr explicit TestItem(size_t key = 0) : key_(key) {}
    constexpr size_t key() const { return key_; }
    void set_key(size_t key) { key_ = key; }

   private:
    size_t key_;
  };

  using TestTree = AATree<size_t, TestItem>;

  // Enough items to fill a five-level full binary tree.
  static constexpr size_t kNumItems = 31;

  // Deterministic seed for repeatable pseudo-random erase/insert sequences.
  static constexpr uint32_t kSeed = 0x12345678u;

  // Number of erase/insert steps in each churn test.
  static constexpr size_t kChurnIterations = 500;

  // Keep the key domain small relative to `kNumItems` so duplicate keys appear
  // throughout the tree during multimap churn.
  static constexpr size_t kNumDistinctKeys = 8;

  static TestTree MakeTree(bool unique_keys) {
    return TestTree(unique_keys, std::less<size_t>{}, [](const TestItem& item) {
      return item.key();
    });
  }

  // Returns the AA-tree upper bound on node height: `2 * floor(log2(n + 1))`.
  static size_t MaxAAHeight(size_t num_nodes) {
    size_t max_level = 0;
    for (size_t n = num_nodes + 1; n > 1; n >>= 1) {
      ++max_level;
    }
    return 2 * max_level;
  }

  // Returns the next pseudo-random key not currently present in `tree`.
  static size_t NextUniqueKey(std::minstd_rand& rng, TestTree& tree) {
    while (true) {
      size_t key = static_cast<size_t>(rng());
      if (tree.find(key) == tree.end()) {
        return key;
      }
    }
  }

  // Verifies that an unmapped item has cleared links, level 0, and
  // `!IsMapped()`.
  static void CheckUnmapped(const AATreeItem& item) {
    EXPECT_FALSE(item.IsMapped());
    EXPECT_EQ(item.GetLevel(), 0u);
    EXPECT_EQ(item.parent_.get(), nullptr);
    EXPECT_EQ(item.left_.get(), nullptr);
    EXPECT_EQ(item.right_.get(), nullptr);
  }

  // Verifies all AA-tree, parent-pointer, `IsMapped`, BST ordering, and height
  // invariants on `tree`.
  static void CheckInvariants(const TestTree& tree, size_t expected_size) {
    EXPECT_EQ(tree.empty(), expected_size == 0);
    if (tree.root_ == nullptr) {
      EXPECT_EQ(expected_size, 0u);
      EXPECT_EQ(tree.size(), 0u);
      return;
    }
    EXPECT_EQ(tree.root_->parent_.get(), nullptr);

    size_t visited = 0;
    size_t max_height = 0;
    size_t prev_key = 0;
    bool has_prev = false;

    auto verify = [&](auto& self,
                      const AATreeItem* node,
                      const AATreeItem* expected_parent,
                      size_t depth) -> void {
      if (node == nullptr) {
        return;
      }
      ++visited;
      ASSERT_LE(visited, expected_size);
      max_height = std::max(max_height, depth);

      EXPECT_EQ(node->parent_.get(), expected_parent);
      EXPECT_TRUE(node->IsMapped());

      uint8_t level = node->GetLevel();
      const AATreeItem* left = node->left_.get();
      const AATreeItem* right = node->right_.get();
      uint8_t left_level = left == nullptr ? 0 : left->GetLevel();
      uint8_t right_level = right == nullptr ? 0 : right->GetLevel();

      // AA-tree level invariants.
      EXPECT_GE(level, 1u);
      if (left == nullptr && right == nullptr) {
        EXPECT_EQ(level, 1u);
      }
      EXPECT_EQ(left_level + 1u, level);
      EXPECT_TRUE(right_level == level || right_level + 1u == level);
      if (right != nullptr && right->right_.get() != nullptr) {
        EXPECT_LT(right->right_->GetLevel(), level);
      }
      if (level > 1u) {
        EXPECT_NE(left, nullptr);
        EXPECT_NE(right, nullptr);
      }

      self(self, left, node, depth + 1);

      size_t key = static_cast<const TestItem*>(node)->key();
      if (has_prev) {
        if (tree.unique_keys()) {
          EXPECT_LT(prev_key, key);
        } else {
          EXPECT_LE(prev_key, key);
        }
      }
      prev_key = key;
      has_prev = true;

      self(self, right, node, depth + 1);
    };

    verify(verify, tree.root_, nullptr, 1);
    EXPECT_EQ(visited, expected_size);
    if (visited == expected_size) {
      EXPECT_EQ(tree.size(), expected_size);
    }
    EXPECT_LE(max_height, MaxAAHeight(expected_size));
  }

  std::array<TestItem, kNumItems> items_;
};

namespace {

// Verifies that erasing the root of a two-node tree (`left_ == nullptr`)
// preserves level 1 and `IsMapped()` on its surviving right-child successor.
TEST_F(AATreeTest, Erase_TwoNodeRootPreservesSuccessorLevel) {
  TestTree tree = MakeTree(/*unique_keys=*/true);
  TestItem root(1);
  TestItem successor(2);
  TestItem new_min(0);

  tree.insert(root);
  tree.insert(successor);
  CheckInvariants(tree, 2);

  tree.erase_one(root);
  CheckUnmapped(root);
  CheckInvariants(tree, 1);

  tree.insert(new_min);
  CheckInvariants(tree, 2);
  EXPECT_EQ(static_cast<const TestItem&>(*tree.begin()).key(), 0u);

  tree.clear();
  CheckUnmapped(successor);
  CheckUnmapped(new_min);
}

// Verifies that erasing leaf nodes rebalances their ancestors.
TEST_F(AATreeTest, Erase_LeafRebalances) {
  // Erases, in post-order, the left subtree of each node on the right spine of
  // the full tree, leaving only the spine.
  constexpr size_t kRemainingItems = 5;

  TestTree tree = MakeTree(/*unique_keys=*/true);
  for (size_t i = 0; i < kNumItems; ++i) {
    items_[i].set_key(i);
    tree.insert(items_[i]);
  }
  CheckInvariants(tree, kNumItems);

  size_t remaining = kNumItems;
  auto erase_post_order = [&](auto& self, size_t lo, size_t hi) -> void {
    if (lo >= hi) {
      return;
    }
    size_t mid = lo + (hi - lo) / 2;
    self(self, lo, mid);
    self(self, mid + 1, hi);
    tree.erase_one(items_[mid]);
    --remaining;
    CheckUnmapped(items_[mid]);
    CheckInvariants(tree, remaining);
  };

  size_t lo = 0;
  while (lo + 1 < kNumItems) {
    size_t mid = lo + (kNumItems - lo) / 2;
    erase_post_order(erase_post_order, lo, mid);
    lo = mid + 1;
  }

  EXPECT_EQ(remaining, kRemainingItems);
  CheckInvariants(tree, kRemainingItems);
  tree.clear();
}

// Verifies that repeatedly erasing the minimum node (`left_ == nullptr`,
// exercising leaf deletion and successor replacement) preserves all invariants.
TEST_F(AATreeTest, Erase_SuccessorReplacementRebalances) {
  TestTree tree = MakeTree(/*unique_keys=*/true);
  std::minstd_rand rng(kSeed);

  for (auto& item : items_) {
    item.set_key(NextUniqueKey(rng, tree));
    tree.insert(item);
  }
  CheckInvariants(tree, kNumItems);

  for (size_t i = 0; i < kChurnIterations; ++i) {
    auto& min_item = static_cast<TestItem&>(*tree.begin());
    tree.erase_one(min_item);
    CheckUnmapped(min_item);
    CheckInvariants(tree, kNumItems - 1);

    min_item.set_key(NextUniqueKey(rng, tree));
    tree.insert(min_item);
    CheckInvariants(tree, kNumItems);
    if (HasFailure()) {
      break;
    }
  }

  tree.clear();
}

// Verifies that pseudo-random erase/insert churn (exercising predecessor
// replacement of internal nodes) preserves all AA-tree invariants.
TEST_F(AATreeTest, Erase_InternalRebalances) {
  TestTree tree = MakeTree(/*unique_keys=*/true);
  std::minstd_rand rng(kSeed);

  for (auto& item : items_) {
    item.set_key(NextUniqueKey(rng, tree));
    tree.insert(item);
  }
  CheckInvariants(tree, kNumItems);

  for (size_t i = 0; i < kChurnIterations; ++i) {
    TestItem& item = items_[rng() % kNumItems];
    tree.erase_one(item);
    CheckUnmapped(item);
    CheckInvariants(tree, kNumItems - 1);

    item.set_key(NextUniqueKey(rng, tree));
    tree.insert(item);
    CheckInvariants(tree, kNumItems);
    if (HasFailure()) {
      break;
    }
  }

  tree.clear();
}

// Verifies that erase/insert churn with duplicate keys preserves all AA-tree
// invariants, including interior duplicate nodes.
TEST_F(AATreeTest, Erase_DuplicateKeysMaintainInvariants) {
  TestTree tree = MakeTree(/*unique_keys=*/false);
  std::minstd_rand rng(kSeed);

  for (size_t i = 0; i < kNumItems; ++i) {
    items_[i].set_key(i % kNumDistinctKeys);
    tree.insert(items_[i]);
  }
  CheckInvariants(tree, kNumItems);

  for (size_t i = 0; i < kChurnIterations; ++i) {
    TestItem& item = items_[rng() % kNumItems];
    tree.erase_one(item);
    CheckUnmapped(item);
    CheckInvariants(tree, kNumItems - 1);

    item.set_key(rng() % kNumDistinctKeys);
    tree.insert(item);
    CheckInvariants(tree, kNumItems);
    if (HasFailure()) {
      break;
    }
  }

  tree.clear();
}

// Verifies that erasing every node one by one until the tree is empty
// preserves all AA-tree invariants, including removing the sole remaining node.
TEST_F(AATreeTest, Erase_UntilEmpty) {
  TestTree tree = MakeTree(/*unique_keys=*/true);
  std::minstd_rand rng(kSeed);

  for (auto& item : items_) {
    item.set_key(NextUniqueKey(rng, tree));
    tree.insert(item);
  }
  CheckInvariants(tree, kNumItems);

  size_t remaining = kNumItems;
  for (auto& item : items_) {
    tree.erase_one(item);
    --remaining;
    CheckUnmapped(item);
    CheckInvariants(tree, remaining);
    if (HasFailure()) {
      tree.clear();
      break;
    }
  }

  EXPECT_TRUE(tree.empty());
}

}  // namespace
}  // namespace pw::containers::internal::test
