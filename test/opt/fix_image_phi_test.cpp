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

#include <string>

#include "test/opt/pass_fixture.h"
#include "test/opt/pass_utils.h"

namespace spvtools {
namespace opt {
namespace {

class FixImagePhiTest : public PassTest<::testing::Test> {
 protected:
  // Runs the pass on |text| and matches the result against its CHECK lines.
  // The result is also validated, which ensures that no OpPhi of an image,
  // sampler or sampled image is left.
  void RunAndMatch(const std::string& text) {
    auto result = SinglePassRunAndMatch<FixImagePhi>(
        text, /* do_validation = */ true);
    EXPECT_EQ(Pass::Status::SuccessWithChange, std::get<1>(result));
  }

  // Runs the pass on |text| and expects it not to change anything.
  void RunAndExpectNoChange(const std::string& text) {
    auto result = SinglePassRunAndDisassemble<FixImagePhi>(
        text, /* skip_nop = */ true, /* do_validation = */ false);
    EXPECT_EQ(Pass::Status::SuccessWithoutChange, std::get<1>(result));
  }
};

// Two loads of the same descriptor merged after a selection.  The OpPhi is
// replaced with a new load in the merge block.
TEST_F(FixImagePhiTest, ReplacesPhiOfLoadsInSelection) {
  const std::string text = R"(
; CHECK: %merge = OpLabel
; CHECK-NEXT: [[load:%\w+]] = OpLoad %image %buffer
; CHECK-NEXT: OpImageWrite [[load]] %uint_0 %uint_1
               OpCapability Shader
               OpCapability ImageBuffer
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpName %image "image"
               OpName %buffer "buffer"
               OpName %merge "merge"
               OpDecorate %buffer DescriptorSet 0
               OpDecorate %buffer Binding 0
       %void = OpTypeVoid
       %bool = OpTypeBool
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
       %cond = OpSpecConstantTrue %bool
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
    %fn_type = OpTypeFunction %void
     %buffer = OpVariable %_ptr_UniformConstant_image UniformConstant
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
               OpSelectionMerge %merge None
               OpBranchConditional %cond %then %else
       %then = OpLabel
          %a = OpLoad %image %buffer
               OpBranch %merge
       %else = OpLabel
          %b = OpLoad %image %buffer
               OpBranch %merge
      %merge = OpLabel
        %phi = OpPhi %image %a %then %b %else
               OpImageWrite %phi %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  RunAndMatch(text);
}

// A resource assigned in a loop that can be skipped by a continue: the loop
// header and the continue block merge each other's value.  Only one load
// reaches the cycle, and it dominates both OpPhi instructions, so they are
// replaced with it.
TEST_F(FixImagePhiTest, ReplacesPhiCycleWithSingleValue) {
  const std::string text = R"(
; CHECK: %header = OpLabel
; CHECK-NEXT: %i = OpPhi %uint
; CHECK-NEXT: OpULessThan
; CHECK: %continue = OpLabel
; CHECK-NEXT: %next = OpIAdd
; CHECK: %exit = OpLabel
; CHECK-NEXT: OpImageWrite %a %uint_0 %uint_1
               OpCapability Shader
               OpCapability ImageBuffer
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpName %image "image"
               OpName %buffer "buffer"
               OpName %a "a"
               OpName %i "i"
               OpName %next "next"
               OpName %header "header"
               OpName %continue "continue"
               OpName %exit "exit"
               OpDecorate %buffer DescriptorSet 0
               OpDecorate %buffer Binding 0
       %void = OpTypeVoid
       %bool = OpTypeBool
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_4 = OpConstant %uint 4
       %cond = OpSpecConstantTrue %bool
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
    %fn_type = OpTypeFunction %void
     %buffer = OpVariable %_ptr_UniformConstant_image UniformConstant
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
          %a = OpLoad %image %buffer
               OpBranch %header
     %header = OpLabel
          %h = OpPhi %image %a %entry %c %continue
          %i = OpPhi %uint %uint_0 %entry %next %continue
        %cmp = OpULessThan %bool %i %uint_4
               OpLoopMerge %exit %continue None
               OpBranchConditional %cmp %body %exit
       %body = OpLabel
               OpSelectionMerge %if_merge None
               OpBranchConditional %cond %skip %if_merge
       %skip = OpLabel
               OpBranch %continue
   %if_merge = OpLabel
               OpBranch %continue
   %continue = OpLabel
          %c = OpPhi %image %h %skip %a %if_merge
       %next = OpIAdd %uint %i %uint_1
               OpBranch %header
       %exit = OpLabel
               OpImageWrite %h %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  RunAndMatch(text);
}

// The same loop, but the resource assigned in the loop comes from a load of
// its own, which is what DXC produces for a struct holding a resource that is
// initialized both before and inside the loop.  No single value dominates the
// OpPhi instructions, so each is replaced with a new load.
TEST_F(FixImagePhiTest, ReplacesPhiCycleOfDistinctLoads) {
  const std::string text = R"(
; CHECK: %header = OpLabel
; CHECK-NEXT: %i = OpPhi %uint
; CHECK-NEXT: [[header_load:%\w+]] = OpLoad %image %buffer
; CHECK-NEXT: OpULessThan
; CHECK: %continue = OpLabel
; CHECK-NEXT: OpLoad %image %buffer
; CHECK-NEXT: %next = OpIAdd
; CHECK: %exit = OpLabel
; CHECK-NEXT: OpImageWrite [[header_load]] %uint_0 %uint_1
               OpCapability Shader
               OpCapability ImageBuffer
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpName %image "image"
               OpName %buffer "buffer"
               OpName %i "i"
               OpName %next "next"
               OpName %header "header"
               OpName %continue "continue"
               OpName %exit "exit"
               OpDecorate %buffer DescriptorSet 0
               OpDecorate %buffer Binding 0
       %void = OpTypeVoid
       %bool = OpTypeBool
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_4 = OpConstant %uint 4
       %cond = OpSpecConstantTrue %bool
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
    %fn_type = OpTypeFunction %void
     %buffer = OpVariable %_ptr_UniformConstant_image UniformConstant
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
          %a = OpLoad %image %buffer
               OpBranch %header
     %header = OpLabel
          %h = OpPhi %image %a %entry %c %continue
          %i = OpPhi %uint %uint_0 %entry %next %continue
        %cmp = OpULessThan %bool %i %uint_4
               OpLoopMerge %exit %continue None
               OpBranchConditional %cmp %body %exit
       %body = OpLabel
          %b = OpLoad %image %buffer
               OpSelectionMerge %if_merge None
               OpBranchConditional %cond %skip %if_merge
       %skip = OpLabel
               OpBranch %continue
   %if_merge = OpLabel
               OpBranch %continue
   %continue = OpLabel
          %c = OpPhi %image %h %skip %b %if_merge
       %next = OpIAdd %uint %i %uint_1
               OpBranch %header
       %exit = OpLabel
               OpImageWrite %h %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  RunAndMatch(text);
}

// A resource that is only assigned inside the loop is undefined when entering
// it.  The undef is ignored, and the OpPhi replaced with a new load.
TEST_F(FixImagePhiTest, IgnoresUndef) {
  const std::string text = R"(
; CHECK: %header = OpLabel
; CHECK-NEXT: %i = OpPhi %uint
; CHECK-NEXT: [[header_load:%\w+]] = OpLoad %image %buffer
; CHECK: %exit = OpLabel
; CHECK-NEXT: OpImageWrite [[header_load]] %uint_0 %uint_1
               OpCapability Shader
               OpCapability ImageBuffer
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpName %image "image"
               OpName %buffer "buffer"
               OpName %i "i"
               OpName %header "header"
               OpName %exit "exit"
               OpDecorate %buffer DescriptorSet 0
               OpDecorate %buffer Binding 0
       %void = OpTypeVoid
       %bool = OpTypeBool
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_4 = OpConstant %uint 4
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
    %fn_type = OpTypeFunction %void
     %buffer = OpVariable %_ptr_UniformConstant_image UniformConstant
      %undef = OpUndef %image
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
               OpBranch %header
     %header = OpLabel
          %h = OpPhi %image %undef %entry %b %continue
          %i = OpPhi %uint %uint_0 %entry %next %continue
        %cmp = OpULessThan %bool %i %uint_4
               OpLoopMerge %exit %continue None
               OpBranchConditional %cmp %body %exit
       %body = OpLabel
          %b = OpLoad %image %buffer
               OpBranch %continue
   %continue = OpLabel
       %next = OpIAdd %uint %i %uint_1
               OpBranch %header
       %exit = OpLabel
               OpImageWrite %h %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  RunAndMatch(text);
}

// Samplers cannot be merged with OpPhi either.
TEST_F(FixImagePhiTest, ReplacesPhiOfSamplers) {
  const std::string text = R"(
; CHECK: %merge = OpLabel
; CHECK-NEXT: OpLoad %sampler %samp
; CHECK-NEXT: OpReturn
               OpCapability Shader
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpName %sampler "sampler"
               OpName %samp "samp"
               OpName %merge "merge"
               OpDecorate %samp DescriptorSet 0
               OpDecorate %samp Binding 0
       %void = OpTypeVoid
       %bool = OpTypeBool
       %cond = OpSpecConstantTrue %bool
    %sampler = OpTypeSampler
%_ptr_UniformConstant_sampler = OpTypePointer UniformConstant %sampler
    %fn_type = OpTypeFunction %void
       %samp = OpVariable %_ptr_UniformConstant_sampler UniformConstant
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
               OpSelectionMerge %merge None
               OpBranchConditional %cond %then %else
       %then = OpLabel
          %a = OpLoad %sampler %samp
               OpBranch %merge
       %else = OpLabel
          %b = OpLoad %sampler %samp
               OpBranch %merge
      %merge = OpLabel
        %phi = OpPhi %sampler %a %then %b %else
               OpReturn
               OpFunctionEnd
)";

  RunAndMatch(text);
}

// Loads of the same element of a descriptor array, through distinct access
// chains.  A new access chain is created along with the new load, and both
// carry the decorations of the instructions they replace.
TEST_F(FixImagePhiTest, ReplacesPhiOfDescriptorArrayElement) {
  const std::string text = R"(
; CHECK: OpDecorate %b NonUniform
; CHECK-NEXT: OpDecorate [[chain:%\w+]] NonUniform
; CHECK-NEXT: OpDecorate [[load:%\w+]] NonUniform
; CHECK: %merge = OpLabel
; CHECK-NEXT: [[chain]] = OpAccessChain %_ptr_UniformConstant_image %heap %uint_2
; CHECK-NEXT: [[load]] = OpLoad %image [[chain]]
; CHECK-NEXT: OpImageWrite [[load]] %uint_0 %uint_1
               OpCapability Shader
               OpCapability ImageBuffer
               OpCapability ShaderNonUniformEXT
               OpExtension "SPV_EXT_descriptor_indexing"
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpName %image "image"
               OpName %heap "heap"
               OpName %b "b"
               OpName %merge "merge"
               OpDecorate %heap DescriptorSet 0
               OpDecorate %heap Binding 0
               OpDecorate %pa NonUniformEXT
               OpDecorate %a NonUniformEXT
               OpDecorate %pb NonUniformEXT
               OpDecorate %b NonUniformEXT
       %void = OpTypeVoid
       %bool = OpTypeBool
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_2 = OpConstant %uint 2
     %uint_4 = OpConstant %uint 4
       %cond = OpSpecConstantTrue %bool
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
  %image_arr = OpTypeArray %image %uint_4
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
%_ptr_UniformConstant_image_arr = OpTypePointer UniformConstant %image_arr
    %fn_type = OpTypeFunction %void
       %heap = OpVariable %_ptr_UniformConstant_image_arr UniformConstant
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
               OpSelectionMerge %merge None
               OpBranchConditional %cond %then %else
       %then = OpLabel
         %pa = OpAccessChain %_ptr_UniformConstant_image %heap %uint_2
          %a = OpLoad %image %pa
               OpBranch %merge
       %else = OpLabel
         %pb = OpAccessChain %_ptr_UniformConstant_image %heap %uint_2
          %b = OpLoad %image %pb
               OpBranch %merge
      %merge = OpLabel
        %phi = OpPhi %image %a %then %b %else
               OpImageWrite %phi %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  RunAndMatch(text);
}

// Merging two different descriptors cannot be expressed without OpPhi.
TEST_F(FixImagePhiTest, LeavesDifferentDescriptorsAlone) {
  const std::string text = R"(
               OpCapability Shader
               OpCapability ImageBuffer
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpDecorate %buffer0 DescriptorSet 0
               OpDecorate %buffer0 Binding 0
               OpDecorate %buffer1 DescriptorSet 0
               OpDecorate %buffer1 Binding 1
       %void = OpTypeVoid
       %bool = OpTypeBool
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
       %cond = OpSpecConstantTrue %bool
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
    %fn_type = OpTypeFunction %void
    %buffer0 = OpVariable %_ptr_UniformConstant_image UniformConstant
    %buffer1 = OpVariable %_ptr_UniformConstant_image UniformConstant
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
               OpSelectionMerge %merge None
               OpBranchConditional %cond %then %else
       %then = OpLabel
          %a = OpLoad %image %buffer0
               OpBranch %merge
       %else = OpLabel
          %b = OpLoad %image %buffer1
               OpBranch %merge
      %merge = OpLabel
        %phi = OpPhi %image %a %then %b %else
               OpImageWrite %phi %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  RunAndExpectNoChange(text);
}

// The loop header carries the descriptor loaded by the previous iteration,
// indexed by the previous value of %i.  Loading it again in the header would
// use the current value of %i instead, so the OpPhi must be left alone.
TEST_F(FixImagePhiTest, LeavesVaryingIndexAlone) {
  const std::string text = R"(
               OpCapability Shader
               OpCapability ImageBuffer
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpDecorate %heap DescriptorSet 0
               OpDecorate %heap Binding 0
       %void = OpTypeVoid
       %bool = OpTypeBool
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_4 = OpConstant %uint 4
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
  %image_arr = OpTypeArray %image %uint_4
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
%_ptr_UniformConstant_image_arr = OpTypePointer UniformConstant %image_arr
    %fn_type = OpTypeFunction %void
       %heap = OpVariable %_ptr_UniformConstant_image_arr UniformConstant
      %undef = OpUndef %image
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
               OpBranch %header
     %header = OpLabel
          %h = OpPhi %image %undef %entry %b %continue
          %i = OpPhi %uint %uint_0 %entry %next %continue
        %cmp = OpULessThan %bool %i %uint_4
               OpLoopMerge %exit %continue None
               OpBranchConditional %cmp %body %exit
       %body = OpLabel
          %p = OpAccessChain %_ptr_UniformConstant_image %heap %i
          %b = OpLoad %image %p
               OpImageWrite %h %uint_0 %uint_1
               OpBranch %continue
   %continue = OpLabel
       %next = OpIAdd %uint %i %uint_1
               OpBranch %header
       %exit = OpLabel
               OpReturn
               OpFunctionEnd
)";

  RunAndExpectNoChange(text);
}

// The only value reaching the OpPhi is not a load, and does not dominate it,
// so neither replacement is possible.
TEST_F(FixImagePhiTest, LeavesNonDominatingValueAlone) {
  const std::string text = R"(
               OpCapability Shader
               OpCapability ImageBuffer
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpDecorate %buffer DescriptorSet 0
               OpDecorate %buffer Binding 0
       %void = OpTypeVoid
       %bool = OpTypeBool
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_4 = OpConstant %uint 4
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
    %fn_type = OpTypeFunction %void
     %buffer = OpVariable %_ptr_UniformConstant_image UniformConstant
      %undef = OpUndef %image
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
               OpBranch %header
     %header = OpLabel
          %h = OpPhi %image %undef %entry %copy %continue
          %i = OpPhi %uint %uint_0 %entry %next %continue
        %cmp = OpULessThan %bool %i %uint_4
               OpLoopMerge %exit %continue None
               OpBranchConditional %cmp %body %exit
       %body = OpLabel
          %b = OpLoad %image %buffer
       %copy = OpCopyObject %image %b
               OpBranch %continue
   %continue = OpLabel
       %next = OpIAdd %uint %i %uint_1
               OpBranch %header
       %exit = OpLabel
               OpImageWrite %h %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  RunAndExpectNoChange(text);
}

// Loads of the same element of a descriptor array, indexed by a value computed
// in the entry block rather than a constant, as with an index read from a
// constant buffer at the top of the shader.  The new access chain reuses it.
TEST_F(FixImagePhiTest, ReplacesPhiOfDescriptorArrayElementWithEntryIndex) {
  const std::string text = R"(
; CHECK: %merge = OpLabel
; CHECK-NEXT: [[chain:%\w+]] = OpAccessChain %_ptr_UniformConstant_image %heap %idx
; CHECK-NEXT: [[load:%\w+]] = OpLoad %image [[chain]]
; CHECK-NEXT: OpImageWrite [[load]] %uint_0 %uint_1
               OpCapability Shader
               OpCapability ImageBuffer
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpName %image "image"
               OpName %heap "heap"
               OpName %idx "idx"
               OpName %merge "merge"
               OpDecorate %heap DescriptorSet 0
               OpDecorate %heap Binding 0
               OpDecorate %cb_type Block
               OpMemberDecorate %cb_type 0 Offset 0
               OpDecorate %cb DescriptorSet 0
               OpDecorate %cb Binding 1
       %void = OpTypeVoid
       %bool = OpTypeBool
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_4 = OpConstant %uint 4
       %cond = OpSpecConstantTrue %bool
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
  %image_arr = OpTypeArray %image %uint_4
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
%_ptr_UniformConstant_image_arr = OpTypePointer UniformConstant %image_arr
    %cb_type = OpTypeStruct %uint
%_ptr_Uniform_cb_type = OpTypePointer Uniform %cb_type
%_ptr_Uniform_uint = OpTypePointer Uniform %uint
    %fn_type = OpTypeFunction %void
       %heap = OpVariable %_ptr_UniformConstant_image_arr UniformConstant
         %cb = OpVariable %_ptr_Uniform_cb_type Uniform
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
    %idx_ptr = OpAccessChain %_ptr_Uniform_uint %cb %uint_0
        %idx = OpLoad %uint %idx_ptr
               OpSelectionMerge %merge None
               OpBranchConditional %cond %then %else
       %then = OpLabel
         %pa = OpAccessChain %_ptr_UniformConstant_image %heap %idx
          %a = OpLoad %image %pa
               OpBranch %merge
       %else = OpLabel
         %pb = OpAccessChain %_ptr_UniformConstant_image %heap %idx
          %b = OpLoad %image %pb
               OpBranch %merge
      %merge = OpLabel
        %phi = OpPhi %image %a %then %b %else
               OpImageWrite %phi %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  RunAndMatch(text);
}

// The loads read the same descriptor but disagree on their decorations, so a
// new load could not carry them: the OpPhi is left alone.
TEST_F(FixImagePhiTest, LeavesMismatchedDecorationsAlone) {
  const std::string text = R"(
               OpCapability Shader
               OpCapability ImageBuffer
               OpCapability ShaderNonUniformEXT
               OpExtension "SPV_EXT_descriptor_indexing"
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpDecorate %buffer DescriptorSet 0
               OpDecorate %buffer Binding 0
               OpDecorate %a NonUniformEXT
       %void = OpTypeVoid
       %bool = OpTypeBool
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
       %cond = OpSpecConstantTrue %bool
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
    %fn_type = OpTypeFunction %void
     %buffer = OpVariable %_ptr_UniformConstant_image UniformConstant
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
               OpSelectionMerge %merge None
               OpBranchConditional %cond %then %else
       %then = OpLabel
          %a = OpLoad %image %buffer
               OpBranch %merge
       %else = OpLabel
          %b = OpLoad %image %buffer
               OpBranch %merge
      %merge = OpLabel
        %phi = OpPhi %image %a %then %b %else
               OpImageWrite %phi %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  RunAndExpectNoChange(text);
}

}  // namespace
}  // namespace opt
}  // namespace spvtools
