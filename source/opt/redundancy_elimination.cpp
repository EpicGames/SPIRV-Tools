// Copyright (c) 2017 Google Inc.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "source/opt/redundancy_elimination.h"

#include <unordered_map>
#include <vector>

#include "source/opt/value_number_table.h"

namespace spvtools {
namespace opt {

Pass::Status RedundancyEliminationPass::Process() {
  bool modified = false;
  ValueNumberTable vnTable(context());

  for (auto& func : *get_module()) {
    if (func.IsDeclaration()) {
      continue;
    }

    // Build the dominator tree for this function. It is how the code is
    // traversed.
    DominatorTree& dom_tree =
        context()->GetDominatorAnalysis(&func)->GetDomTree();

    if (EliminateRedundanciesFrom(dom_tree.GetRoot(), vnTable)) {
      modified = true;
    }
  }
  return (modified ? Status::SuccessWithChange : Status::SuccessWithoutChange);
}

bool RedundancyEliminationPass::EliminateRedundanciesFrom(
    DominatorTreeNode* bb, const ValueNumberTable& vnTable) {
  // UE Change Begin: Scoped value table. Walk the dominator tree depth first
  // with a single value->id map and an undo log, instead of copying the whole
  // map once per dominator tree node (which was ~99% of this pass' time on
  // large shaders). Values made available by a block are removed again when
  // the walk leaves that block's dominator subtree.
  std::unordered_map<uint32_t, uint32_t> value_to_id;
  std::vector<uint32_t> inserted_values;  // undo log
  struct Frame {
    DominatorTreeNode* node;
    size_t next_child;
    size_t undo_mark;
  };
  std::vector<Frame> stack;
  bool modified = false;

  auto process_block = [this, &vnTable, &value_to_id, &inserted_values,
                        &modified](BasicBlock* block) {
    block->ForEachInst([this, &vnTable, &value_to_id, &inserted_values,
                        &modified](Instruction* inst) {
      if (inst->result_id() == 0) {
        return;
      }
      uint32_t value = vnTable.GetValueNumber(inst);
      if (value == 0) {
        return;
      }
      auto candidate = value_to_id.insert({value, inst->result_id()});
      if (candidate.second) {
        inserted_values.push_back(value);
      } else {
        context()->KillNamesAndDecorates(inst);
        context()->ReplaceAllUsesWith(inst->result_id(),
                                      candidate.first->second);
        context()->KillInst(inst);
        modified = true;
      }
    });
  };

  stack.push_back({bb, 0, 0});
  process_block(bb->bb_);
  while (!stack.empty()) {
    DominatorTreeNode* node = stack.back().node;
    const size_t child_index = stack.back().next_child;
    if (child_index < node->children_.size()) {
      stack.back().next_child = child_index + 1;
      DominatorTreeNode* child = node->children_[child_index];
      stack.push_back({child, 0, inserted_values.size()});
      process_block(child->bb_);
    } else {
      // Leaving |node|: drop the values its block made available.
      const size_t undo_mark = stack.back().undo_mark;
      while (inserted_values.size() > undo_mark) {
        value_to_id.erase(inserted_values.back());
        inserted_values.pop_back();
      }
      stack.pop_back();
    }
  }
  return modified;
  // UE Change End: Scoped value table.
}
}  // namespace opt
}  // namespace spvtools
