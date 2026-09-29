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

#include "patch_missing_fragment_outputs_pass.h"

#include <memory>
#include <vector>

#include "source/opt/instruction.h"
#include "source/opt/ir_context.h"

namespace spvtools {
namespace opt {

Pass::Status PatchMissingFragmentOutputsPass::Process() {
  bool modified = false;

  for (Instruction& entryPoint : get_module()->entry_points()) {
    modified |= PatchEntryPoint(&entryPoint);
  }

  return modified ? Status::SuccessWithChange : Status::SuccessWithoutChange;
}

bool PatchMissingFragmentOutputsPass::IsVariableWritten(Instruction* variable) {
  // Access chains and copies only derive new pointers, so follow them down to the actual stores.
  // Reads through any of these pointers must not count as writes.
  std::vector<Instruction*> pointers = {variable};
  while (!pointers.empty()) {
    Instruction* pointer = pointers.back();
    pointers.pop_back();

    const uint32_t pointerId = pointer->result_id();
    bool written = false;
    get_def_use_mgr()->ForEachUser(pointer, [&](Instruction* user) {
      switch (user->opcode()) {
        case spv::Op::OpStore:
        case spv::Op::OpCopyMemory:
        case spv::Op::OpCopyMemorySized:
          // In operand 0 is the target, being the source is only a read.
          if (user->GetSingleWordInOperand(0) == pointerId) {
            written = true;
          }
          break;
        case spv::Op::OpAccessChain:
        case spv::Op::OpInBoundsAccessChain:
        case spv::Op::OpPtrAccessChain:
        case spv::Op::OpCopyObject:
          pointers.push_back(user);
          break;
        default:
          break;
      }
    });

    if (written) {
      return true;
    }
  }

  return false;
}

uint32_t PatchMissingFragmentOutputsPass::GetNullConstantId(uint32_t type_id) {
  auto existing = null_constant_ids_.find(type_id);
  if (existing != null_constant_ids_.end()) {
    return existing->second;
  }

  const uint32_t nullId = context()->TakeNextId();
  std::unique_ptr<Instruction> nullInst(
      new Instruction(context(), spv::Op::OpConstantNull, type_id, nullId,
                      std::initializer_list<Operand>{}));

  context()->AddGlobalValue(std::move(nullInst));
  null_constant_ids_[type_id] = nullId;

  return nullId;
}

bool PatchMissingFragmentOutputsPass::PatchEntryPoint(Instruction* entry_point) {
  // Only fragment shaders export render targets.
  if (spv::ExecutionModel(entry_point->GetSingleWordInOperand(0)) !=
      spv::ExecutionModel::Fragment) {
    return false;
  }

  Function* function =
      context()->GetFunction(entry_point->GetSingleWordInOperand(1));
  if (function == nullptr || function->begin() == function->end()) {
    return false;
  }

  // Function scope OpVariable instructions must stay at the top of the entry block, so the
  // stores go after the last of them. OpLine/OpNoLine and non-semantic debug instructions
  // may be interleaved with the variables, so the first non-OpVariable is not a safe spot.
  BasicBlock* entryBlock = function->entry().get();
  Instruction* insertBefore = nullptr;
  bool firstInst = true;
  for (Instruction& inst : *entryBlock) {
    if (inst.opcode() == spv::Op::OpVariable) {
      insertBefore = inst.NextNode();
    } else if (firstInst) {
      insertBefore = &inst;
    }
    firstInst = false;
  }

  if (insertBefore == nullptr) {
    return false;
  }

  bool modified = false;

  // In operand 2 is the entry point name, 3 onwards are the interface ids. The name is a
  // literal string rather than an id, so the operand type check skips it either way.
  for (uint32_t i = 3; i < entry_point->NumInOperands(); ++i) {
    const Operand& interfaceOperand = entry_point->GetInOperand(i);
    if (interfaceOperand.type != SPV_OPERAND_TYPE_ID) {
      continue;
    }

    const uint32_t variableId = interfaceOperand.words[0];
    Instruction* variable = get_def_use_mgr()->GetDef(variableId);
    if (variable == nullptr || variable->opcode() != spv::Op::OpVariable) {
      continue;
    }

    // From SPIR-V 1.4 the interface lists every global variable, not just inputs and outputs.
    if (spv::StorageClass(variable->GetSingleWordInOperand(0)) !=
        spv::StorageClass::Output) {
      continue;
    }

    // Only render target outputs carry a Location. Built-ins such as SampleMask, FragDepth
    // or FragStencilRefEXT must be left alone, a null value would change coverage or depth.
    if (!get_decoration_mgr()->HasDecoration(variableId, spv::Decoration::Location)) {
      continue;
    }

    if (IsVariableWritten(variable)) {
      continue;
    }

    Instruction* pointerType = get_def_use_mgr()->GetDef(variable->type_id());
    if (pointerType == nullptr ||
        pointerType->opcode() != spv::Op::OpTypePointer) {
      continue;
    }

    const uint32_t valueTypeId = pointerType->GetSingleWordInOperand(1);

    std::vector<Operand> operands;
    operands.push_back({SPV_OPERAND_TYPE_ID, {variableId}});
    operands.push_back({SPV_OPERAND_TYPE_ID, {GetNullConstantId(valueTypeId)}});

    Instruction* store =
        new Instruction(context(), spv::Op::OpStore, 0, 0, operands);
    get_def_use_mgr()->AnalyzeInstDefUse(store);
    store->InsertBefore(insertBefore);

    modified = true;
  }

  return modified;
}

}  // namespace opt
}  // namespace spvtools
