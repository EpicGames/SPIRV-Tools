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

using FixImageTexelPointerTest = PassTest<::testing::Test>;

// The common shape left behind by scalar replacement when an HLSL Interlocked*
// operation is applied to a resource that was reached through a copy: the
// descriptor is loaded, stored into a function scope variable, and that
// variable is handed to OpImageTexelPointer.  The texel pointer should be
// rewritten to name the descriptor directly.
TEST_F(FixImageTexelPointerTest, ForwardFunctionCopy) {
  const std::string text = R"(
; CHECK: OpImageTexelPointer %_ptr_Image_uint %buffer %uint_2 %uint_0
               OpCapability Shader
               OpCapability ImageBuffer
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpName %buffer "buffer"
               OpName %copy "copy"
               OpDecorate %buffer DescriptorSet 0
               OpDecorate %buffer Binding 0
       %void = OpTypeVoid
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_2 = OpConstant %uint 2
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
%_ptr_Function_image = OpTypePointer Function %image
%_ptr_Image_uint = OpTypePointer Image %uint
    %fn_type = OpTypeFunction %void
     %buffer = OpVariable %_ptr_UniformConstant_image UniformConstant
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
       %copy = OpVariable %_ptr_Function_image Function
        %img = OpLoad %image %buffer
               OpStore %copy %img
  %texel_ptr = OpImageTexelPointer %_ptr_Image_uint %copy %uint_2 %uint_0
        %old = OpAtomicIAdd %uint %texel_ptr %uint_1 %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  SinglePassRunAndMatch<FixImageTexelPointer>(text, false);
}

// Repeated stores of the same descriptor are fine; the copy still only ever
// holds the one image.
TEST_F(FixImageTexelPointerTest, ForwardCopyWithRepeatedStores) {
  const std::string text = R"(
; CHECK: OpImageTexelPointer %_ptr_Image_uint %buffer %uint_2 %uint_0
               OpCapability Shader
               OpCapability ImageBuffer
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpName %buffer "buffer"
               OpName %copy "copy"
               OpDecorate %buffer DescriptorSet 0
               OpDecorate %buffer Binding 0
       %void = OpTypeVoid
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_2 = OpConstant %uint 2
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
%_ptr_Function_image = OpTypePointer Function %image
%_ptr_Image_uint = OpTypePointer Image %uint
    %fn_type = OpTypeFunction %void
     %buffer = OpVariable %_ptr_UniformConstant_image UniformConstant
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
       %copy = OpVariable %_ptr_Function_image Function
        %img = OpLoad %image %buffer
               OpStore %copy %img
               OpStore %copy %img
  %texel_ptr = OpImageTexelPointer %_ptr_Image_uint %copy %uint_2 %uint_0
        %old = OpAtomicIAdd %uint %texel_ptr %uint_1 %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  SinglePassRunAndMatch<FixImageTexelPointer>(text, false);
}

// A bindless access chain is a fine source as long as it is available where the
// texel pointer is.
TEST_F(FixImageTexelPointerTest, ForwardCopyOfDescriptorArrayElement) {
  const std::string text = R"(
; CHECK: %chain = OpAccessChain
; CHECK: OpImageTexelPointer %_ptr_Image_uint %chain %uint_2 %uint_0
               OpCapability Shader
               OpCapability ImageBuffer
               OpCapability RuntimeDescriptorArray
               OpExtension "SPV_EXT_descriptor_indexing"
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpName %heap "heap"
               OpName %chain "chain"
               OpDecorate %heap DescriptorSet 0
               OpDecorate %heap Binding 0
       %void = OpTypeVoid
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_2 = OpConstant %uint 2
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
  %image_arr = OpTypeRuntimeArray %image
%_ptr_UniformConstant_arr = OpTypePointer UniformConstant %image_arr
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
%_ptr_Function_image = OpTypePointer Function %image
%_ptr_Image_uint = OpTypePointer Image %uint
    %fn_type = OpTypeFunction %void
       %heap = OpVariable %_ptr_UniformConstant_arr UniformConstant
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
       %copy = OpVariable %_ptr_Function_image Function
      %chain = OpAccessChain %_ptr_UniformConstant_image %heap %uint_1
        %img = OpLoad %image %chain
               OpStore %copy %img
  %texel_ptr = OpImageTexelPointer %_ptr_Image_uint %copy %uint_2 %uint_0
        %old = OpAtomicIAdd %uint %texel_ptr %uint_1 %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  SinglePassRunAndMatch<FixImageTexelPointer>(text, false);
}

// Two different descriptors can reach the copy, so there is no single
// descriptor to forward to and the pass has to leave the module alone.
TEST_F(FixImageTexelPointerTest, LeavesCopyOfTwoDescriptorsAlone) {
  const std::string text = R"(
               OpCapability Shader
               OpCapability ImageBuffer
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpDecorate %buffer_a DescriptorSet 0
               OpDecorate %buffer_a Binding 0
               OpDecorate %buffer_b DescriptorSet 0
               OpDecorate %buffer_b Binding 1
       %void = OpTypeVoid
       %bool = OpTypeBool
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_2 = OpConstant %uint 2
       %true = OpConstantTrue %bool
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
%_ptr_Function_image = OpTypePointer Function %image
%_ptr_Image_uint = OpTypePointer Image %uint
    %fn_type = OpTypeFunction %void
   %buffer_a = OpVariable %_ptr_UniformConstant_image UniformConstant
   %buffer_b = OpVariable %_ptr_UniformConstant_image UniformConstant
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
       %copy = OpVariable %_ptr_Function_image Function
      %img_a = OpLoad %image %buffer_a
               OpStore %copy %img_a
               OpSelectionMerge %merge None
               OpBranchConditional %true %then %merge
       %then = OpLabel
      %img_b = OpLoad %image %buffer_b
               OpStore %copy %img_b
               OpBranch %merge
      %merge = OpLabel
  %texel_ptr = OpImageTexelPointer %_ptr_Image_uint %copy %uint_2 %uint_0
        %old = OpAtomicIAdd %uint %texel_ptr %uint_1 %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  auto result = SinglePassRunAndDisassemble<FixImageTexelPointer>(
      text, /* skip_nop = */ true, /* do_validation = */ false);
  EXPECT_EQ(Pass::Status::SuccessWithoutChange, std::get<1>(result));
}

// The descriptor is already named directly, so there is nothing to forward.
TEST_F(FixImageTexelPointerTest, LeavesDirectDescriptorAlone) {
  const std::string text = R"(
               OpCapability Shader
               OpCapability ImageBuffer
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpName %buffer "buffer"
               OpDecorate %buffer DescriptorSet 0
               OpDecorate %buffer Binding 0
       %void = OpTypeVoid
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_2 = OpConstant %uint 2
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
%_ptr_Image_uint = OpTypePointer Image %uint
    %fn_type = OpTypeFunction %void
     %buffer = OpVariable %_ptr_UniformConstant_image UniformConstant
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
  %texel_ptr = OpImageTexelPointer %_ptr_Image_uint %buffer %uint_2 %uint_0
        %old = OpAtomicIAdd %uint %texel_ptr %uint_1 %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  auto result = SinglePassRunAndDisassemble<FixImageTexelPointer>(
      text, /* skip_nop = */ true, /* do_validation = */ false);
  EXPECT_EQ(Pass::Status::SuccessWithoutChange, std::get<1>(result));
}

// Something other than a load reaches the copy, so the pass cannot tell which
// descriptor it holds.
TEST_F(FixImageTexelPointerTest, LeavesNonLoadSourceAlone) {
  const std::string text = R"(
               OpCapability Shader
               OpCapability ImageBuffer
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpName %buffer "buffer"
               OpName %copy "copy"
               OpDecorate %buffer DescriptorSet 0
               OpDecorate %buffer Binding 0
       %void = OpTypeVoid
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_2 = OpConstant %uint 2
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
   %struct_i = OpTypeStruct %image
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
%_ptr_Function_image = OpTypePointer Function %image
%_ptr_Function_struct = OpTypePointer Function %struct_i
%_ptr_Image_uint = OpTypePointer Image %uint
    %fn_type = OpTypeFunction %void
     %buffer = OpVariable %_ptr_UniformConstant_image UniformConstant
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
       %copy = OpVariable %_ptr_Function_image Function
     %holder = OpVariable %_ptr_Function_struct Function
        %agg = OpLoad %struct_i %holder
        %img = OpCompositeExtract %image %agg 0
               OpStore %copy %img
  %texel_ptr = OpImageTexelPointer %_ptr_Image_uint %copy %uint_2 %uint_0
        %old = OpAtomicIAdd %uint %texel_ptr %uint_1 %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  auto result = SinglePassRunAndDisassemble<FixImageTexelPointer>(
      text, /* skip_nop = */ true, /* do_validation = */ false);
  EXPECT_EQ(Pass::Status::SuccessWithoutChange, std::get<1>(result));
}

// The source pointer is computed after the texel pointer, so forwarding it
// would move a use above its definition.
TEST_F(FixImageTexelPointerTest, LeavesNonDominatingSourceAlone) {
  const std::string text = R"(
               OpCapability Shader
               OpCapability ImageBuffer
               OpCapability RuntimeDescriptorArray
               OpExtension "SPV_EXT_descriptor_indexing"
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpName %heap "heap"
               OpName %chain "chain"
               OpDecorate %heap DescriptorSet 0
               OpDecorate %heap Binding 0
       %void = OpTypeVoid
       %bool = OpTypeBool
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_2 = OpConstant %uint 2
       %true = OpConstantTrue %bool
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
  %image_arr = OpTypeRuntimeArray %image
%_ptr_UniformConstant_arr = OpTypePointer UniformConstant %image_arr
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
%_ptr_Function_image = OpTypePointer Function %image
%_ptr_Image_uint = OpTypePointer Image %uint
    %fn_type = OpTypeFunction %void
       %heap = OpVariable %_ptr_UniformConstant_arr UniformConstant
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
       %copy = OpVariable %_ptr_Function_image Function
  %texel_ptr = OpImageTexelPointer %_ptr_Image_uint %copy %uint_2 %uint_0
        %old = OpAtomicIAdd %uint %texel_ptr %uint_1 %uint_0 %uint_1
               OpSelectionMerge %merge None
               OpBranchConditional %true %then %merge
       %then = OpLabel
      %chain = OpAccessChain %_ptr_UniformConstant_image %heap %uint_1
        %img = OpLoad %image %chain
               OpStore %copy %img
               OpBranch %merge
      %merge = OpLabel
               OpReturn
               OpFunctionEnd
)";

  auto result = SinglePassRunAndDisassemble<FixImageTexelPointer>(
      text, /* skip_nop = */ true, /* do_validation = */ false);
  EXPECT_EQ(Pass::Status::SuccessWithoutChange, std::get<1>(result));
}

// The copy escapes through an access chain, so this pass cannot account for
// everything that might write to it.
TEST_F(FixImageTexelPointerTest, LeavesEscapingCopyAlone) {
  const std::string text = R"(
               OpCapability Shader
               OpCapability ImageBuffer
               OpMemoryModel Logical GLSL450
               OpEntryPoint GLCompute %main "main"
               OpExecutionMode %main LocalSize 1 1 1
               OpName %buffer "buffer"
               OpName %copy "copy"
               OpDecorate %buffer DescriptorSet 0
               OpDecorate %buffer Binding 0
       %void = OpTypeVoid
       %uint = OpTypeInt 32 0
     %uint_0 = OpConstant %uint 0
     %uint_1 = OpConstant %uint 1
     %uint_2 = OpConstant %uint 2
      %image = OpTypeImage %uint Buffer 2 0 0 2 R32ui
   %struct_i = OpTypeStruct %image
%_ptr_UniformConstant_image = OpTypePointer UniformConstant %image
%_ptr_Function_struct = OpTypePointer Function %struct_i
%_ptr_Function_image = OpTypePointer Function %image
%_ptr_Image_uint = OpTypePointer Image %uint
    %fn_type = OpTypeFunction %void
     %buffer = OpVariable %_ptr_UniformConstant_image UniformConstant
       %main = OpFunction %void None %fn_type
      %entry = OpLabel
       %copy = OpVariable %_ptr_Function_struct Function
        %img = OpLoad %image %buffer
      %chain = OpAccessChain %_ptr_Function_image %copy %uint_0
               OpStore %chain %img
  %texel_ptr = OpImageTexelPointer %_ptr_Image_uint %chain %uint_2 %uint_0
        %old = OpAtomicIAdd %uint %texel_ptr %uint_1 %uint_0 %uint_1
               OpReturn
               OpFunctionEnd
)";

  auto result = SinglePassRunAndDisassemble<FixImageTexelPointer>(
      text, /* skip_nop = */ true, /* do_validation = */ false);
  EXPECT_EQ(Pass::Status::SuccessWithoutChange, std::get<1>(result));
}

}  // namespace
}  // namespace opt
}  // namespace spvtools
