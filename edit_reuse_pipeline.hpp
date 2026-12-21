/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <d3d12.h>

#include <cstdint>

namespace renodx::addons::dlss5::edit_reuse {

inline constexpr uint32_t kHistoryRootBase = 7;
inline constexpr uint32_t kReuseRootConstants = 6;
inline constexpr uint32_t kReuseConstantCount = 25;

inline HRESULT SerializeRootSignature(PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize, ID3DBlob** blob, ID3DBlob** errors) {
  D3D12_DESCRIPTOR_RANGE ranges[3]{};
  ranges[0] = {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 5};
  ranges[1] = {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = 1};
  ranges[2] = {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = 1, .BaseShaderRegister = 4};
  D3D12_ROOT_PARAMETER parameters[11]{};
  for (uint32_t table = 0; table < 3; ++table) {
    parameters[table].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[table].DescriptorTable = {1, &ranges[table]};
  }
  for (uint32_t buffer = 0; buffer < 3; ++buffer) {
    parameters[3 + buffer].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[3 + buffer].Descriptor.ShaderRegister = 1 + buffer;
  }
  parameters[kReuseRootConstants].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  parameters[kReuseRootConstants].Constants = {0, 0, kReuseConstantCount};
  for (uint32_t buffer = 0; buffer < 4; ++buffer) {
    parameters[kHistoryRootBase + buffer].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[kHistoryRootBase + buffer].Descriptor.ShaderRegister = 5 + buffer;
  }
  const D3D12_ROOT_SIGNATURE_DESC desc{.NumParameters = 11, .pParameters = parameters};
  return serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1, blob, errors);
}

}  // namespace renodx::addons::dlss5::edit_reuse
