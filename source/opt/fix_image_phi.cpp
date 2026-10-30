// Copyright Epic Games, Inc. All Rights Reserved.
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

#include "source/opt/fix_image_phi.h"

#include <unordered_set>
#include <utility>
#include <vector>

#include "source/opt/ir_builder.h"
#include "source/opt/ir_context.h"

namespace spvtools {
namespace opt {
namespace {
constexpr uint32_t kVariableStorageClassInIdx = 0;
constexpr uint32_t kLoadPointerInIdx = 0;
constexpr uint32_t kLoadMemoryAccessInIdx = 1;
constexpr uint32_t kAccessChainBaseInIdx = 0;
constexpr uint32_t kAccessChainFirstIndexInIdx = 1;

// Selects the uses of an OpPhi to redirect to its replacement.  Decorations of
// the OpPhi are not carried over to the replacement, they are removed along
// with the OpPhi.
bool IsNotDecoration(Instruction* user) { return !user->IsDecoration(); }
}  // namespace

Pass::Status FixImagePhi::Process() {
  bool modified = false;

  for (Function& function : *get_module()) {
    // Collect the ids first: fixing a web removes OpPhi instructions, possibly
    // ones that come later in the function.
    std::vector<uint32_t> phi_ids;
    for (BasicBlock& block : function) {
      block.ForEachPhiInst([this, &phi_ids](Instruction* phi) {
        if (IsImageType(phi->type_id())) {
          phi_ids.push_back(phi->result_id());
        }
      });
    }

    for (uint32_t phi_id : phi_ids) {
      // Skip OpPhi instructions removed along with an earlier web.
      Instruction* phi = get_def_use_mgr()->GetDef(phi_id);
      if (phi == nullptr || phi->opcode() != spv::Op::OpPhi) {
        continue;
      }

      const Status status = FixWeb(phi);
      if (status == Status::Failure) {
        return Status::Failure;
      }
      modified |= status == Status::SuccessWithChange;
    }
  }

  return modified ? Status::SuccessWithChange : Status::SuccessWithoutChange;
}

Pass::Status FixImagePhi::FixWeb(Instruction* phi) {
  std::vector<Instruction*> web;
  std::vector<uint32_t> values;
  CollectWeb(phi, &web, &values);

  // A web only fed by undef has no descriptor to be replaced with.
  if (values.empty()) {
    return Status::SuccessWithoutChange;
  }

  if (values.size() == 1 && ReplaceWithValue(web, values[0])) {
    return Status::SuccessWithChange;
  }

  return ReplaceWithLoads(web, values);
}

void FixImagePhi::CollectWeb(Instruction* phi, std::vector<Instruction*>* web,
                             std::vector<uint32_t>* values) const {
  analysis::DefUseManager* def_use_mgr = get_def_use_mgr();

  std::unordered_set<uint32_t> visited_phis = {phi->result_id()};
  std::unordered_set<uint32_t> visited_values;
  std::vector<Instruction*> worklist = {phi};
  while (!worklist.empty()) {
    Instruction* current = worklist.back();
    worklist.pop_back();
    web->push_back(current);

    // The in operands of OpPhi are pairs of a value and its parent block.
    for (uint32_t i = 0; i < current->NumInOperands(); i += 2) {
      const uint32_t id = current->GetSingleWordInOperand(i);
      Instruction* def = def_use_mgr->GetDef(id);
      if (def->opcode() == spv::Op::OpPhi) {
        if (visited_phis.insert(id).second) {
          worklist.push_back(def);
        }
      } else if (def->opcode() != spv::Op::OpUndef) {
        if (visited_values.insert(id).second) {
          values->push_back(id);
        }
      }
    }
  }
}

bool FixImagePhi::ReplaceWithValue(const std::vector<Instruction*>& web,
                                   uint32_t value_id) {
  // The value has to be available at every OpPhi.  Since every value reaching
  // the web is then the most recent instance of |value_id|, which is also the
  // one available at each OpPhi, each OpPhi is equal to |value_id|.
  Instruction* value = get_def_use_mgr()->GetDef(value_id);
  BasicBlock* value_block = context()->get_instr_block(value);
  if (value_block != nullptr) {
    DominatorAnalysis* dominators =
        context()->GetDominatorAnalysis(value_block->GetParent());
    for (Instruction* phi : web) {
      if (!dominators->Dominates(value, phi)) {
        return false;
      }
    }
  }

  for (Instruction* phi : web) {
    context()->ReplaceAllUsesWithPredicate(phi->result_id(), value_id,
                                           IsNotDecoration);
  }
  KillWeb(web);
  return true;
}

Pass::Status FixImagePhi::ReplaceWithLoads(const std::vector<Instruction*>& web,
                                           const std::vector<uint32_t>& values) {
  analysis::DefUseManager* def_use_mgr = get_def_use_mgr();
  analysis::DecorationManager* decoration_mgr = get_decoration_mgr();

  // Every value must be a load of the same descriptor.  Their decorations, and
  // those of the access chains they load from, must agree as well, so that the
  // new instructions can carry them (NonUniform, for instance).
  Descriptor descriptor;
  if (!GetDescriptor(def_use_mgr->GetDef(values[0]), &descriptor)) {
    return Status::SuccessWithoutChange;
  }
  const uint32_t first_load_id = values[0];
  const uint32_t first_pointer_id =
      def_use_mgr->GetDef(first_load_id)->GetSingleWordInOperand(
          kLoadPointerInIdx);

  for (size_t i = 1; i < values.size(); ++i) {
    const Instruction* load = def_use_mgr->GetDef(values[i]);
    Descriptor other;
    if (!GetDescriptor(load, &other) || other != descriptor) {
      return Status::SuccessWithoutChange;
    }

    const uint32_t pointer_id = load->GetSingleWordInOperand(kLoadPointerInIdx);
    if (!decoration_mgr->HaveTheSameDecorations(values[i], first_load_id) ||
        !decoration_mgr->HaveTheSameDecorations(pointer_id,
                                                first_pointer_id)) {
      return Status::SuccessWithoutChange;
    }
  }

  // Load the descriptor again at the top of each block that has an OpPhi.  The
  // variable and the indices are available everywhere in the function, so the
  // new load always produces the same image as the loads it replaces.
  std::vector<uint32_t> replacements;
  replacements.reserve(web.size());
  for (Instruction* phi : web) {
    Instruction* insert_before = &*context()->get_instr_block(phi)->begin();
    while (insert_before->opcode() == spv::Op::OpPhi) {
      insert_before = insert_before->NextNode();
    }

    InstructionBuilder builder(
        context(), insert_before,
        IRContext::kAnalysisDefUse | IRContext::kAnalysisInstrToBlockMapping);

    uint32_t pointer_id = descriptor.variable_id;
    if (descriptor.access_chain_opcode != spv::Op::OpNop) {
      Instruction* access_chain = builder.AddOpcodeAccessChain(
          descriptor.access_chain_opcode, descriptor.pointer_type_id,
          descriptor.variable_id, descriptor.indices);
      if (access_chain == nullptr) {
        return Status::Failure;
      }
      decoration_mgr->CloneDecorations(first_pointer_id,
                                       access_chain->result_id());
      pointer_id = access_chain->result_id();
    }

    Instruction* load = builder.AddLoad(phi->type_id(), pointer_id);
    if (load == nullptr) {
      return Status::Failure;
    }
    decoration_mgr->CloneDecorations(first_load_id, load->result_id());
    replacements.push_back(load->result_id());
  }

  for (size_t i = 0; i < web.size(); ++i) {
    context()->ReplaceAllUsesWithPredicate(web[i]->result_id(),
                                           replacements[i], IsNotDecoration);
  }
  KillWeb(web);
  return Status::SuccessWithChange;
}

bool FixImagePhi::GetDescriptor(const Instruction* load,
                                Descriptor* descriptor) const {
  if (load->opcode() != spv::Op::OpLoad) {
    return false;
  }

  // A volatile load is not guaranteed to produce the same value again.
  if (load->NumInOperands() > kLoadMemoryAccessInIdx &&
      (load->GetSingleWordInOperand(kLoadMemoryAccessInIdx) &
       uint32_t(spv::MemoryAccessMask::Volatile)) != 0) {
    return false;
  }

  analysis::DefUseManager* def_use_mgr = get_def_use_mgr();
  Instruction* pointer =
      def_use_mgr->GetDef(load->GetSingleWordInOperand(kLoadPointerInIdx));

  Descriptor result;
  result.pointer_type_id = pointer->type_id();

  Instruction* variable = pointer;
  if (pointer->opcode() == spv::Op::OpAccessChain ||
      pointer->opcode() == spv::Op::OpInBoundsAccessChain) {
    // Each index must have the same value wherever the descriptor is loaded
    // again.
    for (uint32_t i = kAccessChainFirstIndexInIdx; i < pointer->NumInOperands();
         ++i) {
      const uint32_t index_id = pointer->GetSingleWordInOperand(i);
      if (!IsInvariant(index_id)) {
        return false;
      }
      result.indices.push_back(index_id);
    }

    result.access_chain_opcode = pointer->opcode();
    variable =
        def_use_mgr->GetDef(pointer->GetSingleWordInOperand(kAccessChainBaseInIdx));
  }

  // Descriptors live in UniformConstant storage, which the shader cannot
  // write to.
  if (variable->opcode() != spv::Op::OpVariable ||
      spv::StorageClass(variable->GetSingleWordInOperand(
          kVariableStorageClassInIdx)) != spv::StorageClass::UniformConstant) {
    return false;
  }

  result.variable_id = variable->result_id();
  *descriptor = std::move(result);
  return true;
}

bool FixImagePhi::IsInvariant(uint32_t id) const {
  Instruction* def = get_def_use_mgr()->GetDef(id);

  // Each use of undef may produce a different value.
  if (def->opcode() == spv::Op::OpUndef) {
    return false;
  }

  BasicBlock* block = context()->get_instr_block(def);
  if (block == nullptr) {
    // Constants, and the like, at module scope.  Function parameters also have
    // no block, and do not change within the function.
    return true;
  }

  // The entry block cannot be the target of a branch, so it executes once.
  return block == &*block->GetParent()->begin();
}

bool FixImagePhi::IsImageType(uint32_t type_id) const {
  switch (get_def_use_mgr()->GetDef(type_id)->opcode()) {
    case spv::Op::OpTypeImage:
    case spv::Op::OpTypeSampler:
    case spv::Op::OpTypeSampledImage:
      return true;
    default:
      return false;
  }
}

void FixImagePhi::KillWeb(const std::vector<Instruction*>& web) {
  for (Instruction* phi : web) {
    context()->KillInst(phi);
  }
}

}  // namespace opt
}  // namespace spvtools
