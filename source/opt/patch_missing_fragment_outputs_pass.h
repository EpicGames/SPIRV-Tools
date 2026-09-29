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

#ifndef SOURCE_OPT_PATCH_MISSING_FRAGMENT_OUTPUTS_
#define SOURCE_OPT_PATCH_MISSING_FRAGMENT_OUTPUTS_

#include <unordered_map>

#include "source/opt/ir_context.h"
#include "source/opt/module.h"
#include "source/opt/pass.h"

namespace spvtools {
namespace opt {

// Stores a null value into every Location-decorated fragment output that the shader declares
// but never writes. Built-in outputs are left untouched.
class PatchMissingFragmentOutputsPass : public Pass {
 public:
  const char* name() const override { return "patch-missing-fragment-outputs"; }
  Status Process() override;

 private:
  bool PatchEntryPoint(Instruction* entry_point);
  bool IsVariableWritten(Instruction* variable);
  uint32_t GetNullConstantId(uint32_t type_id);

  std::unordered_map<uint32_t, uint32_t> null_constant_ids_;
};

}  // namespace opt
}  // namespace spvtools

#endif  // SOURCE_OPT_PATCH_MISSING_FRAGMENT_OUTPUTS_
