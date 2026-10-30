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

#ifndef SOURCE_OPT_FIX_IMAGE_PHI_H_
#define SOURCE_OPT_FIX_IMAGE_PHI_H_

#include <vector>

#include "source/opt/ir_context.h"
#include "source/opt/pass.h"

namespace spvtools {
namespace opt {

// This pass removes OpPhi instructions whose result is an image, a sampler or
// a sampled image, when every value that can reach the OpPhi is the same
// descriptor.
//
// HLSL allows resources to be copied around by value, in particular as members
// of structs.  When such a struct is assigned in control flow, e.g.
//
//   FShaderPrintContext Global = InitShaderPrintContext(false, ...);
//   for (...)
//   {
//     FShaderPrintContext Local = InitShaderPrintContext(true, ...);
//     if (...) continue;
//     Global = Local;
//   }
//   Print(Global, ...);
//
// the SSA rewrite pass has to merge the resource member of |Global| with OpPhi
// instructions, which is invalid for these types in shaders:
//
//   %a = OpLoad %type_buffer_image %buffer
//        ...
//   %h = OpPhi %type_buffer_image %a %preheader %c %continue    ; loop header
//        ...
//   %b = OpLoad %type_buffer_image %buffer
//        ...
//   %c = OpPhi %type_buffer_image %h %if_continue %b %body      ; continue
//
// Nothing else in the pipeline removes these: every load of an image gets its
// own value number, so %a and %b are never found to be equal, and the folding
// rules only look at one OpPhi at a time, so even when only a single load
// reaches it, a cycle of OpPhi instructions such as %h and %c above is never
// recognized as redundant.
//
// Since a descriptor cannot be modified by the shader, all of these values are
// the same image.  For each group of OpPhi instructions that only feed each
// other (a "web"), the pass looks at the values entering the web from outside:
//
//  - If they are all the same id, and that id dominates every OpPhi in the
//    web, the OpPhi instructions are replaced with it.
//  - Otherwise, if they are all loads of the same descriptor, each OpPhi is
//    replaced with a new load of that descriptor placed in its block.  A
//    descriptor is a UniformConstant variable, optionally indexed by an access
//    chain whose indices are the same value for the whole invocation, so that
//    a new load is guaranteed to produce the same image.
//
// OpUndef values are ignored, since any image is a valid refinement of undef.
// Webs that merge different descriptors are left alone.
//
// The original loads become dead and are removed by the aggressive DCE pass
// that follows in the legalization pipeline.
class FixImagePhi : public Pass {
 public:
  const char* name() const override { return "fix-image-phi"; }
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
  // Identifies the descriptor a load reads from: a UniformConstant variable,
  // and the indices of the access chain into it, if any.
  struct Descriptor {
    spv::Op access_chain_opcode = spv::Op::OpNop;
    uint32_t pointer_type_id = 0;
    uint32_t variable_id = 0;
    std::vector<uint32_t> indices;

    bool operator==(const Descriptor& other) const {
      return access_chain_opcode == other.access_chain_opcode &&
             pointer_type_id == other.pointer_type_id &&
             variable_id == other.variable_id && indices == other.indices;
    }
    bool operator!=(const Descriptor& other) const {
      return !(*this == other);
    }
  };

  // Tries to remove the web of OpPhi instructions |phi| belongs to.  Returns
  // SuccessWithChange if the web was removed.
  Status FixWeb(Instruction* phi);

  // Collects in |web| the OpPhi instructions that are reachable from |phi|
  // through OpPhi operands, and in |values| the ids of the other instructions
  // used as operands by them, excluding OpUndef.
  void CollectWeb(Instruction* phi, std::vector<Instruction*>* web,
                  std::vector<uint32_t>* values) const;

  // Replaces each OpPhi of |web| with |value_id|, if that is valid.  Returns
  // true on success.
  bool ReplaceWithValue(const std::vector<Instruction*>& web,
                        uint32_t value_id);

  // Replaces each OpPhi of |web| with a new load of the descriptor that all of
  // the loads in |values| read, if they all read the same one.  Returns
  // SuccessWithChange on success, and Failure if ids ran out.
  Status ReplaceWithLoads(const std::vector<Instruction*>& web,
                          const std::vector<uint32_t>& values);

  // If |load| is a plain load of a descriptor, fills |descriptor| and returns
  // true.
  bool GetDescriptor(const Instruction* load, Descriptor* descriptor) const;

  // Returns true if |id| has the same value everywhere in its function: it is
  // either defined at module scope, or in the entry block of its function,
  // which is never executed more than once.
  bool IsInvariant(uint32_t id) const;

  // Returns true if |type_id| is a type that cannot be the result of an OpPhi.
  bool IsImageType(uint32_t type_id) const;

  // Removes the OpPhi instructions of |web| once all of their uses have been
  // replaced.
  void KillWeb(const std::vector<Instruction*>& web);
};

}  // namespace opt
}  // namespace spvtools

#endif  // SOURCE_OPT_FIX_IMAGE_PHI_H_
