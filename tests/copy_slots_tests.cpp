/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
#define CINTERFACE
#include <d3d12.h>
#include <cstddef>
#include <cmd_slots.hpp>
#include <present_renderer_slots.hpp>

namespace addon = renodx::addons::dlss5;
static_assert(offsetof(ID3D12GraphicsCommandListVtbl, CopyResource) / sizeof(void*) == addon::kCmdSlotCopyResource);
static_assert(offsetof(ID3D12GraphicsCommandListVtbl, CopyTextureRegion) / sizeof(void*) == addon::kCmdSlotCopyTextureRegion);
static_assert(offsetof(ID3D12GraphicsCommandListVtbl, ResourceBarrier) / sizeof(void*) == addon::kCmdSlotResourceBarrier);
static_assert(offsetof(ID3D12CommandQueueVtbl, ExecuteCommandLists) / sizeof(void*) == addon::kQueueSlotExecuteCommandLists);
static_assert(offsetof(ID3D12CommandQueueVtbl, Signal) / sizeof(void*) == addon::kQueueSlotSignal);
static_assert(offsetof(ID3D12CommandQueueVtbl, Wait) / sizeof(void*) == addon::kQueueSlotWait);
static_assert(offsetof(ID3D12GraphicsCommandList7Vtbl, Barrier) / sizeof(void*) == addon::kCmdSlot7Barrier);
static_assert(offsetof(ID3D12GraphicsCommandListVtbl, ClearState) / sizeof(void*) == addon::kCmdSlotClearState);
static_assert(offsetof(ID3D12GraphicsCommandListVtbl, SetPipelineState) / sizeof(void*) == addon::kCmdSlotSetPipelineState);
static_assert(offsetof(ID3D12GraphicsCommandListVtbl, SetDescriptorHeaps) / sizeof(void*) == addon::kCmdSlotSetDescriptorHeaps);
namespace slots = native_renderer_slots;
static_assert(offsetof(ID3D12DeviceVtbl, CreateGraphicsPipelineState) / sizeof(void*) == slots::DEVICE_GRAPHICS_PSO);
static_assert(offsetof(ID3D12DeviceVtbl, CreateRootSignature) / sizeof(void*) == slots::DEVICE_ROOT);
static_assert(offsetof(ID3D12DeviceVtbl, CreateConstantBufferView) / sizeof(void*) == slots::DEVICE_CBV);
static_assert(offsetof(ID3D12DeviceVtbl, CreateShaderResourceView) / sizeof(void*) == slots::DEVICE_SRV);
static_assert(offsetof(ID3D12DeviceVtbl, CreateUnorderedAccessView) / sizeof(void*) == slots::DEVICE_UAV);
static_assert(offsetof(ID3D12DeviceVtbl, CreateRenderTargetView) / sizeof(void*) == slots::DEVICE_RTV);
static_assert(offsetof(ID3D12DeviceVtbl, CopyDescriptors) / sizeof(void*) == slots::DEVICE_COPY_BATCH);
static_assert(offsetof(ID3D12DeviceVtbl, CopyDescriptorsSimple) / sizeof(void*) == slots::DEVICE_COPY);
static_assert(offsetof(ID3D12Device2Vtbl, CreatePipelineState) / sizeof(void*) == slots::DEVICE2_STREAM_PSO);
static_assert(offsetof(ID3D12GraphicsCommandListVtbl, IASetPrimitiveTopology) / sizeof(void*) == slots::LIST_TOPOLOGY);
static_assert(offsetof(ID3D12GraphicsCommandListVtbl, RSSetViewports) / sizeof(void*) == slots::LIST_VIEWPORT);
static_assert(offsetof(ID3D12GraphicsCommandListVtbl, RSSetScissorRects) / sizeof(void*) == slots::LIST_SCISSOR);
static_assert(offsetof(ID3D12GraphicsCommandListVtbl, SetGraphicsRootSignature) / sizeof(void*) == slots::LIST_ROOT);
static_assert(offsetof(ID3D12GraphicsCommandListVtbl, SetGraphicsRootDescriptorTable) / sizeof(void*) == slots::LIST_TABLE);
static_assert(offsetof(ID3D12GraphicsCommandListVtbl, SetGraphicsRoot32BitConstant) / sizeof(void*) == slots::LIST_DWORD);
static_assert(offsetof(ID3D12GraphicsCommandListVtbl, SetGraphicsRoot32BitConstants) / sizeof(void*) == slots::LIST_DWORDS);
static_assert(offsetof(ID3D12GraphicsCommandListVtbl, OMSetRenderTargets) / sizeof(void*) == slots::LIST_TARGETS);
static_assert(offsetof(ID3D12GraphicsCommandListVtbl, ClearRenderTargetView) / sizeof(void*) == slots::LIST_CLEAR_TARGET);
static_assert(offsetof(ID3D12GraphicsCommandList4Vtbl, BeginRenderPass) / sizeof(void*) == slots::LIST4_BEGIN_PASS);
int main() { return 0; }
