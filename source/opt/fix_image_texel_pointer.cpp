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

#include "source/opt/fix_image_texel_pointer.h"

#include <vector>

#include "source/opt/ir_context.h"

namespace spvtools {
namespace opt {
namespace {
constexpr uint32_t kVariableStorageClassInIdx = 0;
constexpr uint32_t kStoreObjectInIdx = 1;
constexpr uint32_t kLoadPointerInIdx = 0;
// The Image operand is the first operand of OpImageTexelPointer, and the
// second one of OpUntypedImageTexelPointerEXT (which takes the image type
// first).
constexpr uint32_t kImageTexelPointerImageInIdx = 0;
constexpr uint32_t kUntypedImageTexelPointerImageInIdx = 1;

// Returns the index of the Image operand of |texel_ptr|.
uint32_t GetImageOperandIndex(const Instruction* texel_ptr) {
  return texel_ptr->opcode() == spv::Op::OpUntypedImageTexelPointerEXT
             ? kUntypedImageTexelPointerImageInIdx
             : kImageTexelPointerImageInIdx;
}
}  // namespace

Pass::Status FixImageTexelPointer::Process() {
  bool modified = false;

  for (Function& function : *get_module()) {
    for (BasicBlock& block : function) {
      for (Instruction& inst : block) {
        if (inst.opcode() != spv::Op::OpImageTexelPointer &&
            inst.opcode() != spv::Op::OpUntypedImageTexelPointerEXT) {
          continue;
        }
        modified |= FixTexelPointer(&inst);
      }
    }
  }

  return modified ? Status::SuccessWithChange : Status::SuccessWithoutChange;
}

bool FixImageTexelPointer::FixTexelPointer(Instruction* texel_ptr) {
  const uint32_t image_idx = GetImageOperandIndex(texel_ptr);
  const uint32_t original_id = texel_ptr->GetSingleWordInOperand(image_idx);

  // Follow chains of copies.  A bound is not needed for termination because
  // each step moves to the pointer a value was loaded from, and a variable
  // cannot transitively hold a copy of itself, but keep one anyway so that
  // malformed input cannot spin forever.
  uint32_t pointer_id = original_id;
  for (uint32_t i = 0; i < 16; ++i) {
    uint32_t source_id = GetSourcePointer(pointer_id, texel_ptr);
    if (source_id == 0) {
      break;
    }
    pointer_id = source_id;
  }

  if (pointer_id == original_id) {
    return false;
  }

  texel_ptr->SetInOperand(image_idx, {pointer_id});
  context()->UpdateDefUse(texel_ptr);
  return true;
}

uint32_t FixImageTexelPointer::GetSourcePointer(uint32_t pointer_id,
                                                Instruction* use) {
  analysis::DefUseManager* def_use_mgr = get_def_use_mgr();
  Instruction* variable = def_use_mgr->GetDef(pointer_id);
  if (variable == nullptr || variable->opcode() != spv::Op::OpVariable) {
    return 0;
  }

  // Only local copies are worth looking through.  A descriptor already lives
  // in UniformConstant storage, and anything else is not something this pass
  // is able to reason about.
  const auto storage_class = spv::StorageClass(
      variable->GetSingleWordInOperand(kVariableStorageClassInIdx));
  if (storage_class != spv::StorageClass::Function &&
      storage_class != spv::StorageClass::Private) {
    return 0;
  }

  // The variable has to hold nothing but copies of a single descriptor, so
  // every store to it must store the same value and nothing else may be able
  // to change it.
  uint32_t stored_id = 0;
  bool supported = true;
  def_use_mgr->ForEachUser(variable, [this, pointer_id, &stored_id,
                                      &supported](Instruction* user) {
    if (!supported) {
      return;
    }
    if (!IsSupportedUse(user, pointer_id)) {
      supported = false;
      return;
    }
    if (user->opcode() != spv::Op::OpStore) {
      return;
    }
    const uint32_t object_id = user->GetSingleWordInOperand(kStoreObjectInIdx);
    if (stored_id == 0) {
      stored_id = object_id;
    } else if (stored_id != object_id) {
      supported = false;
    }
  });

  if (!supported || stored_id == 0) {
    return 0;
  }

  // The stored value must be a plain load of another pointer to an image; the
  // descriptor it names is the one the texel pointer really wants.
  Instruction* stored_inst = def_use_mgr->GetDef(stored_id);
  if (stored_inst == nullptr || stored_inst->opcode() != spv::Op::OpLoad) {
    return 0;
  }

  const uint32_t source_id =
      stored_inst->GetSingleWordInOperand(kLoadPointerInIdx);
  if (!IsPointerToImage(source_id)) {
    return 0;
  }

  // The source pointer may be computed inside the function (an access chain
  // into a descriptor array, say), in which case it has to be available where
  // the texel pointer is.
  Instruction* source_inst = def_use_mgr->GetDef(source_id);
  if (source_inst == nullptr || !IsAvailableAt(source_inst, use)) {
    return 0;
  }

  return source_id;
}

bool FixImageTexelPointer::IsSupportedUse(const Instruction* inst,
                                          uint32_t var_id) const {
  if (inst->IsDecoration() || inst->opcode() == spv::Op::OpName ||
      inst->IsCommonDebugInstr() || inst->IsNonSemanticInstruction()) {
    return true;
  }

  switch (inst->opcode()) {
    case spv::Op::OpLoad:
    case spv::Op::OpImageTexelPointer:
    case spv::Op::OpUntypedImageTexelPointerEXT:
      return true;
    case spv::Op::OpStore:
      // A store *of* the variable's address would let it escape; only a store
      // *to* it is understood here.
      return inst->GetSingleWordInOperand(kStoreObjectInIdx) != var_id;
    default:
      // Access chains, copies, function calls, ... could all reach the
      // variable in ways this pass does not track.
      return false;
  }
}

bool FixImageTexelPointer::IsAvailableAt(Instruction* inst, Instruction* use) {
  BasicBlock* block = context()->get_instr_block(inst);
  if (block == nullptr) {
    // Module scope instruction, e.g. a global OpVariable.
    return true;
  }

  BasicBlock* use_block = context()->get_instr_block(use);
  if (use_block == nullptr || block->GetParent() != use_block->GetParent()) {
    return false;
  }

  return context()->GetDominatorAnalysis(block->GetParent())->Dominates(inst,
                                                                        use);
}

bool FixImageTexelPointer::IsPointerToImage(uint32_t pointer_id) const {
  Instruction* pointer = get_def_use_mgr()->GetDef(pointer_id);
  if (pointer == nullptr) {
    return false;
  }

  analysis::Type* type = context()->get_type_mgr()->GetType(pointer->type_id());
  if (type == nullptr) {
    return false;
  }

  analysis::Pointer* pointer_type = type->AsPointer();
  if (pointer_type == nullptr) {
    return false;
  }

  return pointer_type->pointee_type()->AsImage() != nullptr;
}

}  // namespace opt
}  // namespace spvtools
