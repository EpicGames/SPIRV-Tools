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

#ifndef SOURCE_OPT_FIX_IMAGE_TEXEL_POINTER_H_
#define SOURCE_OPT_FIX_IMAGE_TEXEL_POINTER_H_

#include "source/opt/ir_context.h"
#include "source/opt/pass.h"

namespace spvtools {
namespace opt {

// This pass rewrites the Image operand of OpImageTexelPointer (and
// OpUntypedImageTexelPointerEXT) so that it refers to the variable the
// descriptor actually lives in, rather than to a function-local copy of it.
//
// HLSL allows resources to be copied around by value: assigned to locals or
// statics, stored into structs, and passed to functions by value.  DXC lowers
// those copies literally and relies on legalization to remove them.  Loads and
// stores of an image object are removed by the SSA rewrite passes, but a
// variable that is also consumed by OpImageTexelPointer cannot be promoted --
// that instruction needs a *pointer*, not a value -- so scalar replacement
// leaves behind:
//
//   %copy = OpVariable %_ptr_Function_type_buffer_image Function
//   %img  = OpLoad %type_buffer_image %resource
//           OpStore %copy %img
//   %ptr  = OpImageTexelPointer %_ptr_Image_uint %copy %index %uint_0
//   %old  = OpAtomicIAdd %uint %ptr %uint_1 %uint_0 %value
//
// which is invalid SPIR-V: storing to an object of type OpTypeImage is
// forbidden (VUID-StandaloneSpirv-OpTypeImage-06924).  This shows up in HLSL
// as an Interlocked* operation on an RWBuffer/RWTexture reached through a copy,
// e.g. `InterlockedAdd(Ctx.Buffers.RWEntryBuffer[2], 1, Index)` where `Ctx` is
// a by-value struct parameter holding the resource.
//
// Since a descriptor cannot be modified by the shader, every load of it yields
// the same image, so the copy can simply be bypassed:
//
//   %ptr  = OpImageTexelPointer %_ptr_Image_uint %resource %index %uint_0
//
// The store and the variable are then dead, and the aggressive DCE pass that
// follows in the legalization pipeline removes them.  Note that this pass only
// forwards the pointer; it deliberately leaves the dead code for DCE.
class FixImageTexelPointer : public Pass {
 public:
  const char* name() const override { return "fix-image-texel-pointer"; }
  Status Process() override;

  IRContext::Analysis GetPreservedAnalyses() override {
    return IRContext::kAnalysisDefUse |
           IRContext::kAnalysisInstrToBlockMapping |
           IRContext::kAnalysisDecorations | IRContext::kAnalysisCombinators |
           IRContext::kAnalysisCFG | IRContext::kAnalysisDominatorAnalysis |
           IRContext::kAnalysisLoopAnalysis | IRContext::kAnalysisNameMap |
           IRContext::kAnalysisConstants | IRContext::kAnalysisTypes;
  }

 private:
  // Rewrites the Image operand of |texel_ptr| to bypass any function-local
  // copies of the descriptor.  Returns true if the operand was changed.
  bool FixTexelPointer(Instruction* texel_ptr);

  // If |pointer_id| is a variable that only ever holds a copy of a descriptor
  // loaded from somewhere else, returns the id of the pointer it was loaded
  // from.  Returns 0 if |pointer_id| is not such a copy, or if the descriptor
  // it was loaded from is not usable at |use|.
  uint32_t GetSourcePointer(uint32_t pointer_id, Instruction* use);

  // Returns true if |inst| is a use of the variable |var_id| that this pass
  // knows how to look through.
  bool IsSupportedUse(const Instruction* inst, uint32_t var_id) const;

  // Returns true if |inst| is available at |use|, i.e. it is either a module
  // scope instruction or it dominates |use|.
  bool IsAvailableAt(Instruction* inst, Instruction* use);

  // Returns true if |pointer_id| is a pointer whose pointee type is
  // OpTypeImage.
  bool IsPointerToImage(uint32_t pointer_id) const;
};

}  // namespace opt
}  // namespace spvtools

#endif  // SOURCE_OPT_FIX_IMAGE_TEXEL_POINTER_H_
