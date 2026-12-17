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

#include "pw_interrupt/fake_context.h"

#include "pw_interrupt/context.h"
#include "pw_unit_test/framework.h"

namespace pw::interrupt {
namespace {

class FakeContextTest : public ::testing::Test {
 protected:
  void TearDown() override { fake::SetInInterruptContextCallback(nullptr); }
};

TEST_F(FakeContextTest, ReturnsFalseByDefault) {
  EXPECT_FALSE(InInterruptContext());
}

TEST_F(FakeContextTest, CallbackOverridesReturnValue) {
  bool in_interrupt = false;
  fake::SetInInterruptContextCallback([&] { return in_interrupt; });

  EXPECT_FALSE(InInterruptContext());

  in_interrupt = true;
  EXPECT_TRUE(InInterruptContext());
}

TEST_F(FakeContextTest, NullCallbackResetsToFalse) {
  fake::SetInInterruptContextCallback([] { return true; });
  EXPECT_TRUE(InInterruptContext());

  fake::SetInInterruptContextCallback(nullptr);
  EXPECT_FALSE(InInterruptContext());
}

}  // namespace
}  // namespace pw::interrupt
