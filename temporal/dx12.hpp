/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#pragma once

#include <FidelityFX/host/backends/dx12/ffx_dx12.h>
#include <FidelityFX/host/ffx_opticalflow.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <memory>
#include <new>
#include <optional>
#include <ranges>
#include <vector>

#include "../temporal_backend_api.hpp"
#include "amd_flow_guides.h"
#include "amd_flow_guides_plan.h"
#include "amd_flow_guides_retry.h"
#include "amd_flow_guides_seam.h"
#include "amd_flow_plan.hpp"
#include "amd_flow_search.h"
#include "amd_flow_status.hpp"
#include "../brand.h"
#include "depth_worker.hpp"
#if defined(NR_NEXUS_DEV_CONTROL)
#include "dev_xefg_stage_timing.hpp"
#endif
#include "nvof_stage.hpp"
#include "standalone_xefg_camera.hpp"
#include "standalone_xefg_virtual_camera.hpp"

namespace renodx::addons::dlss5::temporal_backend::dx12 {

using Microsoft::WRL::ComPtr;
inline constexpr uint32_t DESCRIPTORS_PER_PASS = 32;
inline constexpr uint32_t PASSES_PER_SOURCE = 9;
inline constexpr uint32_t DEPTH_COVERAGE_OFFSET = 5 * sizeof(float);
namespace camera = standalone_xefg_camera;

inline DXGI_FORMAT NativeDepthSrvFormat(const D3D12_RESOURCE_DESC& depth) {
  if (depth.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || depth.DepthOrArraySize != 1
      || depth.SampleDesc.Count != 1 || (depth.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0) {
    return DXGI_FORMAT_UNKNOWN;
  }
  switch (depth.Format) {
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R32_FLOAT: return depth.Format;
    case DXGI_FORMAT_R32_TYPELESS: return DXGI_FORMAT_R32_FLOAT;
    case DXGI_FORMAT_R24G8_TYPELESS: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    case DXGI_FORMAT_R32G8X24_TYPELESS: return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
    case DXGI_FORMAT_R16_TYPELESS:
      return (depth.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0 ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_UNKNOWN;
    default: return DXGI_FORMAT_UNKNOWN;
  }
}

struct Surface {
  ComPtr<ID3D12Resource> texture;
  D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;

  bool Create(ID3D12Device* device, uint32_t width, uint32_t height, DXGI_FORMAT format, bool writable) {
    const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_DEFAULT};
    const D3D12_RESOURCE_DESC description{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                          .Width = width,
                                          .Height = height,
                                          .DepthOrArraySize = 1,
                                          .MipLevels = 1,
                                          .Format = format,
                                          .SampleDesc = {1, 0},
                                          .Flags = (writable ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE)};
    return SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                     state, nullptr, IID_PPV_ARGS(&texture)));
  }

  void Transition(ID3D12GraphicsCommandList* commands, D3D12_RESOURCE_STATES next) {
    if (state == next) return;
    const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                         .Transition = {.pResource = texture.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = state, .StateAfter = next}};
    commands->ResourceBarrier(1, &barrier);
    state = next;
  }
};

struct AmdFlowWorkspace {
  static constexpr uint32_t SEARCH_SRV_COUNT = 9;
  static constexpr uint32_t SEARCH_UAV_COUNT = 3;
  // Clear, four reductions, coarse search, four child levels and contour.
  static constexpr uint32_t MAX_SEARCH_PASSES = 1 + 4 + 1 + 4 * 3 + 3;
  static constexpr uint64_t BUDGET_BYTES = 40;
  static constexpr uint64_t CONTOUR_RECORD_BYTES = 3 * sizeof(uint32_t);

  struct SearchConstants {
    AnalysisExtent analysis_extent, output_extent;
    uint32_t mode = 0, level = 0, parent_step = 0, window_stride = 0;
    AnalysisExtent parent_extent, source_extent;
    uint32_t restart_limit = 0;
    uint32_t contour_pixel_limit = 0;
    uint32_t has_native_depth = 0, contour_enabled = 0;
    std::array<float, 4> source_visible{}, depth_view{};
    uint32_t search_scratch_offset = 0;
  };
  static_assert(sizeof(SearchConstants) == 25 * sizeof(uint32_t));

  enum class GuidePass : uint32_t {
    CLEAR = 1, PLAN, RESOLVE, FINISH, TALLY, THIN_PLAN, THIN_TALLY, THIN_RESOLVE, THIN_FINISH, PHASE_PLAN, PHASE_VERIFY,
  };
  // Matches the guide shader's scratch header and the y/z/w members of padding.
  static constexpr uint64_t GUIDE_WORK_HEADER_BYTES = AmdFlowStatusSlot::GUIDE_WORK_BYTES + sizeof(uint32_t);
  static constexpr uint64_t GUIDE_WORK_TILE_BYTES = 4 * sizeof(uint32_t);
  static constexpr uint64_t GUIDE_WORK_BATCH_BYTES = 2 * sizeof(uint32_t);
  static constexpr uint64_t GUIDE_PHASE_CELL_BYTES = 5 * sizeof(uint32_t);
  static constexpr uint32_t GUIDE_WORK_BATCH_TILES = 256;
  static constexpr uint32_t GUIDE_REVISIT_LIMIT_CONSTANT = 29;
  static constexpr uint32_t GUIDE_PASS_CONSTANT = 31;

  AmdFlowPlan plan;
  ComPtr<ID3D12RootSignature> search_root, guides_root;
  ComPtr<ID3D12PipelineState> search_pipeline, guides_pipeline;
  ComPtr<ID3D12PipelineState> guide_plan_pipeline, guide_retry_pipeline;
  ComPtr<ID3D12DescriptorHeap> descriptors;
  Buffer budget;
  Buffer guide_work;
  bool can_revisit_thin = false;
  D3D12_RESOURCE_STATES budget_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  std::array<Surface, 4> pyramid;
  std::array<std::array<Surface, 2>, 5> seeds;
  camera::FrameId recording;
  ComPtr<ID3D12Fence> last_use_fence;
  uint64_t last_use_value = 0;

  AmdFlowFallback Initialize(ID3D12Device* device) {
    const auto create_pipeline = [&](uint32_t srv_count, uint32_t uav_count, uint32_t constants, uint32_t budget_register,
                                     Shader shader, ID3D12RootSignature** root, ID3D12PipelineState** pipeline) {
      if (*root == nullptr) {
        const D3D12_DESCRIPTOR_RANGE ranges[]{
            {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = srv_count},
            {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = uav_count}};
        D3D12_ROOT_PARAMETER parameters[4]{};
        parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        parameters[0].Constants = {.ShaderRegister = 0, .Num32BitValues = constants};
        parameters[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        parameters[3].Descriptor = {.ShaderRegister = budget_register};
        for (uint32_t index = 0; index < 2; ++index) {
          parameters[index + 1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
          parameters[index + 1].DescriptorTable = {.NumDescriptorRanges = 1, .pDescriptorRanges = &ranges[index]};
        }
        const D3D12_STATIC_SAMPLER_DESC sampler{.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
            .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP, .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
            .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP, .MaxLOD = D3D12_FLOAT32_MAX};
        const D3D12_ROOT_SIGNATURE_DESC signature{.NumParameters = 4, .pParameters = parameters,
                                                  .NumStaticSamplers = 1, .pStaticSamplers = &sampler};
        ComPtr<ID3DBlob> blob;
        auto status = D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr);
        if (FAILED(status)) return status;
        status = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(root));
        if (FAILED(status)) return status;
      }
      const D3D12_COMPUTE_PIPELINE_STATE_DESC description{.pRootSignature = *root,
          .CS = {.pShaderBytecode = shader.data, .BytecodeLength = shader.size}};
      return device->CreateComputePipelineState(&description, IID_PPV_ARGS(pipeline));
    };
    auto status = create_pipeline(SEARCH_SRV_COUNT, SEARCH_UAV_COUNT, sizeof(SearchConstants) / 4, 3,
        {.data = __amd_flow_search.data(), .size = __amd_flow_search.size()},
        search_root.GetAddressOf(), search_pipeline.GetAddressOf());
    if (FAILED(status)) {
      return (status == E_OUTOFMEMORY ? AmdFlowFallback::RESOURCES_UNAVAILABLE : AmdFlowFallback::SHADER_UNAVAILABLE);
    }
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    D3D12_FEATURE_DATA_FORMAT_SUPPORT motion_format{.Format = DXGI_FORMAT_R16G16_FLOAT};
    if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options)))
        && options.TypedUAVLoadAdditionalFormats
        && SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &motion_format, sizeof(motion_format)))
        && (motion_format.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0) {
      status = create_pipeline(22, 6, 36, 6, {.data = __amd_flow_guides_plan.data(), .size = __amd_flow_guides_plan.size()},
                               guides_root.GetAddressOf(), guide_plan_pipeline.GetAddressOf());
      if (SUCCEEDED(status)) {
        status = create_pipeline(22, 6, 36, 6, {.data = __amd_flow_guides_seam.data(), .size = __amd_flow_guides_seam.size()},
                                 guides_root.GetAddressOf(), guides_pipeline.GetAddressOf());
      }
      if (FAILED(status)) {
        guide_plan_pipeline.Reset();
        guides_pipeline.Reset();
      }
      D3D12_FEATURE_DATA_FORMAT_SUPPORT confidence_format{.Format = DXGI_FORMAT_R16_FLOAT};
      if (SUCCEEDED(status)
          && SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &confidence_format, sizeof(confidence_format)))
          && (confidence_format.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_LOAD) != 0) {
        can_revisit_thin = SUCCEEDED(create_pipeline(22, 6, 36, 6,
            {.data = __amd_flow_guides_retry.data(), .size = __amd_flow_guides_retry.size()},
            guides_root.GetAddressOf(), guide_retry_pipeline.GetAddressOf()));
      }
    }
    if (guides_pipeline == nullptr) {
      status = create_pipeline(22, 6, 36, 6, {.data = __amd_flow_guides.data(), .size = __amd_flow_guides.size()},
                               guides_root.GetAddressOf(), guides_pipeline.GetAddressOf());
    }
    if (FAILED(status)) {
      return (status == E_OUTOFMEMORY ? AmdFlowFallback::RESOURCES_UNAVAILABLE : AmdFlowFallback::SHADER_UNAVAILABLE);
    }
    const auto guide_batches = (plan.guide_tiles + GUIDE_WORK_BATCH_TILES - 1) / GUIDE_WORK_BATCH_TILES;
    const auto coarse_cells = plan.flow_cells;
    const uint64_t phase_bytes = can_revisit_thin ? GUIDE_PHASE_CELL_BYTES * coarse_cells.width * coarse_cells.height : 0u;
    const uint64_t guide_bytes = GUIDE_WORK_HEADER_BYTES + plan.guide_tiles * GUIDE_WORK_TILE_BYTES
                                 + guide_batches * GUIDE_WORK_BATCH_BYTES;
    if (!budget.Create(device, BUDGET_BYTES + plan.guide_tiles * CONTOUR_RECORD_BYTES + plan.search_scratch_bytes)) {
      return AmdFlowFallback::RESOURCES_UNAVAILABLE;
    }
    if (!guide_work.Create(device, guide_bytes + phase_bytes)) {
      if (!can_revisit_thin || !guide_work.Create(device, guide_bytes)) return AmdFlowFallback::RESOURCES_UNAVAILABLE;
      can_revisit_thin = false;
    }
    const D3D12_DESCRIPTOR_HEAP_DESC heap{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
        .NumDescriptors = RING_SIZE * MAX_SEARCH_PASSES * (SEARCH_SRV_COUNT + SEARCH_UAV_COUNT),
        .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&descriptors)))) return AmdFlowFallback::RESOURCES_UNAVAILABLE;
    for (uint32_t index = 0; index <= plan.coarsest; ++index) {
      const auto& level = plan.levels[index];
      if (index != 0 && !pyramid[index - 1].Create(device, level.extent.width, level.extent.height, DXGI_FORMAT_R16G16_FLOAT, true)) {
        return AmdFlowFallback::RESOURCES_UNAVAILABLE;
      }
      for (auto& seed : seeds[index]) {
        if (!seed.Create(device, level.windows.width, level.windows.height, DXGI_FORMAT_R16G16B16A16_FLOAT, true)) {
          return AmdFlowFallback::RESOURCES_UNAVAILABLE;
        }
      }
    }
    return AmdFlowFallback::NONE;
  }

  void DispatchPlannedGuides(ID3D12GraphicsCommandList* commands, AnalysisExtent guide,
                            ID3D12Resource* motion, ID3D12Resource* confidence, bool has_native_depth) const {
    const auto select = [&](GuidePass pass) {
      commands->SetComputeRoot32BitConstant(0, static_cast<uint32_t>(pass), GUIDE_PASS_CONSTANT);
    };
    const D3D12_RESOURCE_BARRIER work_order{.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .UAV = {.pResource = guide_work.resource.Get()}};
    if (guide_plan_pipeline != nullptr) {
      commands->SetPipelineState(guide_plan_pipeline.Get());
    }
    const uint32_t limits[]{plan.guide_revisit_limit, AMD_FLOW_GUIDE_TAP_LIMIT};
    commands->SetComputeRoot32BitConstants(0, 2, limits, GUIDE_REVISIT_LIMIT_CONSTANT);
    select(GuidePass::CLEAR);
    commands->Dispatch(1, 1, 1);
    commands->ResourceBarrier(1, &work_order);
    const uint32_t groups_x = (guide.width + 7) / 8;
    const uint32_t groups_y = (guide.height + 7) / 8;
    const uint32_t tiles = groups_x * groups_y;
    const uint32_t batches = (tiles + GUIDE_WORK_BATCH_TILES - 1) / GUIDE_WORK_BATCH_TILES;
    select(GuidePass::PLAN);
    commands->Dispatch(groups_x, groups_y, 1);
    commands->ResourceBarrier(1, &work_order);
    select(GuidePass::TALLY);
    commands->Dispatch(batches, 1, 1);
    commands->ResourceBarrier(1, &work_order);
    select(GuidePass::RESOLVE);
    commands->Dispatch(1, 1, 1);
    const D3D12_RESOURCE_BARRIER finish_order[]{
        work_order,
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .UAV = {.pResource = motion}},
        {.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .UAV = {.pResource = confidence}}};
    commands->ResourceBarrier(3, finish_order);
    if (guide_plan_pipeline != nullptr) {
      commands->SetPipelineState(guides_pipeline.Get());
    }
    select(GuidePass::FINISH);
    commands->Dispatch(groups_x, groups_y, 1);
    if (can_revisit_thin && has_native_depth) {
      // The same tile storage is free after the primary pass and seam writes.
      const uint32_t tile_groups = (tiles + 63u) / 64u;
      const auto coarse = plan.flow_cells;
      const uint32_t phase_groups = (coarse.width * coarse.height + 63u) / 64u;
      commands->ResourceBarrier(3, finish_order);
      commands->SetPipelineState(guide_retry_pipeline.Get());
      select(GuidePass::THIN_PLAN);
      commands->Dispatch(tile_groups, 1, 1);
      commands->ResourceBarrier(1, &work_order);
      select(GuidePass::PHASE_PLAN);
      commands->Dispatch(phase_groups, 1, 1);
      commands->ResourceBarrier(1, &work_order);
      select(GuidePass::THIN_TALLY);
      commands->Dispatch(batches, 1, 1);
      commands->ResourceBarrier(1, &work_order);
      select(GuidePass::THIN_RESOLVE);
      commands->Dispatch(1, 1, 1);
      commands->ResourceBarrier(1, &work_order);
      select(GuidePass::PHASE_VERIFY);
      commands->Dispatch(phase_groups, 1, 1);
      commands->ResourceBarrier(1, &work_order);
      select(GuidePass::THIN_FINISH);
      commands->Dispatch(tile_groups, 1, 1);
    }
  }

  void CopyGuideWork(ID3D12GraphicsCommandList* commands, ID3D12Resource* destination) const {
    D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
        .Transition = {.pResource = guide_work.resource.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
            .StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
    commands->ResourceBarrier(1, &barrier);
    commands->CopyBufferRegion(destination, AmdFlowStatusSlot::GUIDE_WORK_OFFSET,
                                guide_work.resource.Get(), 0, AmdFlowStatusSlot::GUIDE_WORK_BYTES);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    commands->ResourceBarrier(1, &barrier);
  }

  void Record(ID3D12Device* device, const FrameDx12& frame, uint32_t descriptor_size, AnalysisExtent guide,
              ID3D12Resource* current, ID3D12Resource* previous, ID3D12Resource* scene,
              ID3D12Resource* current_source, ID3D12Resource* previous_source,
              const std::array<float, 4>& visible, DXGI_FORMAT depth_format, bool dynamic_budget) {
    auto* commands = frame.commands;
    const auto transition_budget = [&](D3D12_RESOURCE_STATES next) {
      if (budget_state == next) return;
      const D3D12_RESOURCE_BARRIER barrier{
          .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
          .Transition = {.pResource = budget.resource.Get(), .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                         .StateBefore = budget_state, .StateAfter = next}};
      commands->ResourceBarrier(1, &barrier);
      budget_state = next;
    };
    transition_budget(D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12DescriptorHeap* heaps[]{descriptors.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    commands->SetComputeRootSignature(search_root.Get());
    commands->SetPipelineState(search_pipeline.Get());
    commands->SetComputeRootUnorderedAccessView(3, budget.resource->GetGPUVirtualAddress());
    auto cpu = descriptors->GetCPUDescriptorHandleForHeapStart();
    auto gpu = descriptors->GetGPUDescriptorHandleForHeapStart();
    const auto stride = descriptor_size * (SEARCH_SRV_COUNT + SEARCH_UAV_COUNT);
    const auto start = frame.slot * MAX_SEARCH_PASSES * stride;
    cpu.ptr += start;
    gpu.ptr += start;
    const auto dispatch = [&](SearchConstants settings, ID3D12Resource* luma, std::array<Surface, 2>* parent,
                                const std::array<Surface*, SEARCH_UAV_COUNT>& destinations) {
      const bool contour_pass = settings.mode == 5 || settings.mode == 9;
      const std::array sources{current, previous, luma, (parent != nullptr ? (*parent)[0].texture.Get() : nullptr),
          (parent != nullptr ? (*parent)[1].texture.Get() : nullptr), scene,
          (contour_pass ? current_source : nullptr), (contour_pass ? previous_source : nullptr),
          (contour_pass ? frame.native_depth : nullptr)};
      const auto source_format = (contour_pass ? current_source->GetDesc().Format : DXGI_FORMAT_R16G16B16A16_FLOAT);
      const std::array source_formats{DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT,
          DXGI_FORMAT_R16G16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32_UINT,
          source_format, source_format, depth_format};
      for (uint32_t index = 0; index < sources.size(); ++index) {
        const D3D12_SHADER_RESOURCE_VIEW_DESC view{.Format = source_formats[index],
            .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D, .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
            .Texture2D = {.MipLevels = 1}};
        device->CreateShaderResourceView(sources[index], &view, {cpu.ptr + index * descriptor_size});
      }
      for (uint32_t index = 0; index < destinations.size(); ++index) {
        auto* surface = destinations[index];
        if (surface != nullptr) {
          surface->Transition(commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        const D3D12_UNORDERED_ACCESS_VIEW_DESC view{.Format = (index == 0 ? DXGI_FORMAT_R16G16_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT),
                                                    .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
        device->CreateUnorderedAccessView((surface != nullptr ? surface->texture.Get() : nullptr), nullptr, &view,
                                          {cpu.ptr + (SEARCH_SRV_COUNT + index) * descriptor_size});
      }
      settings.search_scratch_offset = static_cast<uint32_t>(BUDGET_BYTES + plan.guide_tiles * CONTOUR_RECORD_BYTES);
      commands->SetComputeRoot32BitConstants(0, sizeof(settings) / 4, &settings, 0);
      commands->SetComputeRootDescriptorTable(1, gpu);
      commands->SetComputeRootDescriptorTable(2, {gpu.ptr + SEARCH_SRV_COUNT * descriptor_size});
      if (settings.mode == 3 || settings.mode == 7) {
        commands->Dispatch(1, 1, 1);
      } else {
        const uint32_t windows_per_group = (settings.mode == 1 ? 1u : contour_pass ? 64u : 8u);
        commands->Dispatch((settings.output_extent.width + windows_per_group - 1) / windows_per_group,
                           (settings.output_extent.height + windows_per_group - 1) / windows_per_group, 1);
      }
      if (settings.mode >= 2) {
        const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV,
                                             .UAV = {.pResource = budget.resource.Get()}};
        commands->ResourceBarrier(1, &barrier);
      }
      for (auto* surface : destinations) {
        if (surface != nullptr) {
          surface->Transition(commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
      }
      cpu.ptr += stride;
      gpu.ptr += stride;
    };
    dispatch({.mode = 3}, nullptr, nullptr, {});
    const auto analysis = plan.levels[0].extent;
    for (uint32_t index = 1; index <= plan.coarsest; ++index) {
      dispatch({.analysis_extent = analysis, .output_extent = plan.levels[index].extent, .level = 1u << index,
                .source_extent = plan.levels[index - 1].extent},
               (index > 1 ? pyramid[index - 2].texture.Get() : nullptr), nullptr, {&pyramid[index - 1], nullptr, nullptr});
    }
    const bool local_restarts = !FitsFixedAmdFlowBudget(plan);
    for (uint32_t remaining = plan.coarsest + 1; remaining != 0; --remaining) {
      const auto index = remaining - 1;
      const bool coarse = index == plan.coarsest;
      const auto& child = plan.levels[index];
      const auto& parent = plan.levels[coarse ? index : index + 1];
      SearchConstants settings{.analysis_extent = analysis, .output_extent = child.windows, .mode = (coarse ? 1u : 2u),
                .level = 1u << index, .parent_step = parent.step, .window_stride = child.step,
                .parent_extent = parent.windows, .source_extent = child.extent, .restart_limit = plan.restart_limit};
      auto* luma = (index != 0 ? pyramid[index - 1].texture.Get() : nullptr);
      auto* parent_seeds = (coarse ? nullptr : &seeds[index + 1]);
      if (!coarse && local_restarts) {
        settings.mode = 6;
        dispatch(settings, luma, parent_seeds, {});
        settings.mode = 7;
        dispatch(settings, nullptr, nullptr, {});
        settings.mode = 8;
      }
      dispatch(settings, luma, parent_seeds, {nullptr, &seeds[index][0], &seeds[index][1]});
    }
    const auto source_desc = current_source->GetDesc();
    SearchConstants contour{.analysis_extent = analysis, .output_extent = guide, .mode = 5,
              .source_extent = {static_cast<uint32_t>(source_desc.Width), source_desc.Height}, .restart_limit = plan.restart_limit,
              .contour_pixel_limit = plan.contour_pixel_limit, .has_native_depth = (frame.native_depth != nullptr ? 1u : 0u),
              .contour_enabled = (dynamic_budget ? 1u : 0u), .source_visible = visible,
              .depth_view = {frame.depth_view_scale_x, frame.depth_view_scale_y, frame.depth_view_offset_x, frame.depth_view_offset_y}};
    dispatch(contour, nullptr, nullptr, {});
    if (dynamic_budget) {
      contour.mode = 7;
      dispatch(contour, nullptr, nullptr, {});
      contour.mode = 9;
      dispatch(contour, nullptr, nullptr, {});
      transition_budget(D3D12_RESOURCE_STATE_COPY_SOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    } else {
      transition_budget(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    recording = {frame.source_generation, frame.source_sequence};
  }
};

struct AmdFlowPreparation {
  std::unique_ptr<AmdFlowWorkspace> workspace;
  AmdFlowFallback fallback = AmdFlowFallback::RESOURCES_UNAVAILABLE;
  std::atomic<bool> complete = false;

  struct Job {
    std::shared_ptr<AmdFlowPreparation> preparation;
    ComPtr<ID3D12Device> device;
    HMODULE module = nullptr;
  };

  static DWORD WINAPI Prepare(void* argument) noexcept {
    HMODULE module;
    {
      const std::unique_ptr<Job> job(static_cast<Job*>(argument));
      module = job->module;
      auto& preparation = *job->preparation;
      preparation.fallback = preparation.workspace->Initialize(job->device.Get());
      preparation.complete.store(true, std::memory_order_release);
    }
    FreeLibraryAndExitThread(module, 0);
  }

  static std::shared_ptr<AmdFlowPreparation> Start(ID3D12Device* device, const AmdFlowPlan& plan) noexcept {
    try {
      auto preparation = std::make_shared<AmdFlowPreparation>();
      preparation->workspace = std::make_unique<AmdFlowWorkspace>();
      preparation->workspace->plan = plan;
      auto job = std::make_unique<Job>(Job{.preparation = preparation, .device = ComPtr<ID3D12Device>(device)});
      if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&Prepare), &job->module)) {
        return {};
      }
      // The worker owns its device and workspace. It never refers to the recording context.
      auto* argument = job.release();
      const auto thread = CreateThread(nullptr, 0, Prepare, argument, 0, nullptr);
      if (thread == nullptr) {
        job.reset(argument);
        FreeLibrary(job->module);
        return {};
      }
      CloseHandle(thread);
      return preparation;
    } catch (const std::bad_alloc&) {
      return {};
    }
  }
};

struct Output {
  Surface motion;
  Surface depth;
  Surface resolved_depth;
  Surface confidence;
  Surface vectors;
  Buffer alignment;
  ComPtr<ID3D12Resource> feedback;
  ComPtr<ID3D12Resource> body_readback;
  ComPtr<ID3D12Fence> feedback_fence;
  uint64_t feedback_value = 0, feedback_generation = 0, feedback_sequence = 0;
  ID3D12Resource* coverage_depth = nullptr;
  bool propagation_feedback = false;
  AmdFlowStatusSlot amd_status;
  AmdFlowReceiptDx12 amd_flow;
  MotionSourceDx12 motion_source = MotionSourceDx12::UNAVAILABLE;
  std::shared_ptr<Anchor> anchor;
  bool media_anchor = false;
};

struct StandaloneEstimateSlot {
  std::shared_ptr<DepthSession> session;
  Buffer input;
  Buffer output;
  DepthSession::Binding binding;
  Surface depth;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> convert;
  camera::FrameId prepared;
  bool writes_coverage = false;
  uint64_t reference_sequence = 0;
#if defined(NR_NEXUS_DEV_CONTROL)
  xefg_stage_timing::Sample timing;
  ComPtr<ID3D12GraphicsCommandList> timed_compute_begin;
  ID3D12Fence* timed_depth_fence = nullptr;
  uint64_t timed_depth_value = 0;

  void MarkComputeBegin(ID3D12Device* device, const StandaloneDepthPrefixDx12& prefix) {
    timed_depth_fence = nullptr;
    timed_depth_value = 0;
    if (!timing.Active() || prefix.depth_fence == nullptr || prefix.depth_value == 0) return;
    const auto opened = timed_compute_begin == nullptr
        ? device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, allocator.Get(), nullptr,
                                    IID_PPV_ARGS(&timed_compute_begin))
        : timed_compute_begin->Reset(allocator.Get(), nullptr);
    if (FAILED(opened)) return;
    timing.Mark(timed_compute_begin.Get(), 0);
    if (FAILED(timed_compute_begin->Close())) {
      timed_compute_begin.Reset();
      return;
    }
    timed_depth_fence = prefix.depth_fence;
    timed_depth_value = prefix.depth_value;
  }
#endif

  bool Initialize(ID3D12Device* device, uint32_t width, uint32_t height) {
    const uint64_t pixels = uint64_t{session->width} * session->height;
    const auto list_type = session->queue->GetDesc().Type;
    depth.state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    return input.Create(device, pixels * 3 * sizeof(float))
        && output.Create(device, pixels * sizeof(float))
        && session->Bind(input.resource.Get(), output.resource.Get(), &binding)
        && depth.Create(device, width, height, DXGI_FORMAT_R16_FLOAT, true)
        && SUCCEEDED(device->CreateCommandAllocator(list_type, IID_PPV_ARGS(&allocator)))
        && SUCCEEDED(device->CreateCommandList(0, list_type, allocator.Get(), nullptr, IID_PPV_ARGS(&convert)))
        && SUCCEEDED(convert->Close());
  }
};

struct Context {
  using Constants = GuideConstants;
  ComPtr<ID3D12Device> device;
  ComPtr<ID3D12RootSignature> root;
  ComPtr<ID3D12PipelineState> pipeline;
  ComPtr<ID3D12DescriptorHeap> descriptors;
  std::array<Surface, 2> source_color;
  std::array<Surface, 2> analysis_color;
  Surface scene_change;
  std::array<Output, RING_SIZE> outputs;
  std::unique_ptr<AmdFlowWorkspace> amd_workspace;
  std::shared_ptr<AmdFlowPreparation> amd_preparation;
  AmdFlowFallback amd_setup_failure = AmdFlowFallback::NONE;
  camera::FrameId amd_retry_frame;
  ComPtr<ID3D12Fence> amd_retry_fence;
  uint64_t amd_retry_value = 0;
  std::array<std::shared_ptr<Anchor>, RING_SIZE> pending_anchors;
  std::shared_ptr<AnchorWorker> anchor_worker;
  std::shared_ptr<CurrentDepthModel> current_depth;
  DepthModelInput depth_model_input = DepthModelInput::ORIGINAL;
  std::array<std::unique_ptr<StandaloneEstimateSlot>, RING_SIZE> standalone_estimates;
  std::atomic<AnchorWorker*> stage_worker{nullptr};
  std::atomic<bool> stage_refresh{false};
  std::shared_ptr<Anchor> verified_media_anchor;
  std::filesystem::path assets;
  std::vector<uint8_t> scratch;
  FfxInterface backend{};
  FfxOpticalflowContext optical_flow{};
  bool created = false;
  bool depth_history_valid = false;
  bool depth_support_low = false;
  bool anchor_refresh_due = true;
  bool estimate_depth = true;
  bool normalize_native_depth = false;
  bool body_only = false;
  bool previous_native_only = false;
  uint32_t descriptor_size = 0;
  uint32_t width = 0, height = 0, analysis_width = 0, analysis_height = 0, depth_width = 0, depth_height = 0;
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  uint64_t generation = 0, sequence = 0, dispatched_sources = 0, requested_anchor = 0;
  uint64_t flow_sequence = 0, flow_sources = 0;
  uint64_t feedback_sequence = 0, anchor_floor = 0;
  uint64_t depth_anchor_sequence = 0, depth_failure_sequence = 0;
  static constexpr uint64_t ANCHOR_INTERVAL = 15;
  static constexpr uint64_t EARLIEST_ANCHOR_REFRESH = 5;
  static constexpr uint64_t MAX_PROPAGATED_ANCHOR_AGE = 2 * ANCHOR_INTERVAL;
  uint32_t previous_source = 0, previous_slot = 0;
  struct CameraSample {
    camera::FrameId frame;
    uint32_t x = 0, y = 0, width = 0, height = 0;
    bool missed_cutoff = false;
    bool contains_estimated_depth = false;
  };
  std::unique_ptr<camera::D3D12Gather> camera_gather;
  std::array<CameraSample, camera::D3D12Gather::SLOT_COUNT> camera_samples;
  std::unique_ptr<camera::Tracker> camera_tracker;
  CameraEstimateDx12 confirmed_camera;
  CameraSampleFrameDx12 previous_camera_input;
  uint32_t previous_camera_transfer = 0;
  camera::FrameId camera_resource_mismatch;
  std::optional<std::array<float, 2>> previous_jitter;
  std::array<float, 4> previous_visible{};
  DXGI_COLOR_SPACE_TYPE previous_color_space = DXGI_COLOR_SPACE_CUSTOM;
  std::array<OutputDx12, RING_SIZE> receipts{};
  std::unique_ptr<NvofMotionStage> nvof_motion;
  struct NvofWorkset {
    NvofQuality quality = NvofQuality::BALANCED;
    AnalysisExtent extent;
    uint32_t grid = 4;
    bool temporal_hints = true;
    bool fit_device_extent = false;
    bool operator==(const NvofWorkset&) const = default;
  };
  std::optional<NvofWorkset> nvof_configuration, nvof_unavailable;
  NvofSettingsReceiptDx12 nvof_failed_settings;
  const char* nvof_unavailable_reason = nullptr;
  bool nvof_was_used = false;
  bool standalone_estimate_requested = false;

  void EnableStandaloneEstimate(ID3D12CommandQueue* queue, ID3D12CommandQueue* preferred = nullptr) {
    if constexpr (!DA2_RESEARCH_BUILD) return;
    standalone_estimate_requested = true;
    if (current_depth != nullptr || queue == nullptr || assets.empty() || body_only
        || queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) return;
    auto state = std::make_shared<CurrentDepthModel>();
    state->device = device;
    state->queue = queue;
    state->preferred_queue = preferred;
    state->assets = assets;
    state->model_input = depth_model_input;
    auto argument = std::make_unique<std::shared_ptr<CurrentDepthModel>>(state);
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(&LoadCurrentDepthModel), &state->module)) return;
    auto* worker_argument = argument.release();
    const auto worker = CreateThread(nullptr, 0, LoadCurrentDepthModel, worker_argument, 0, nullptr);
    if (worker == nullptr) {
      delete worker_argument;
      FreeLibrary(state->module);
      return;
    }
    current_depth = std::move(state);
    CloseHandle(worker);
  }

  bool EnqueueStandaloneEstimate(const FrameDx12& input, StandaloneEstimatedGuidesDx12* result) {
    *result = {};
    if (input.slot >= standalone_estimates.size()) return false;
    const auto& target = standalone_estimates[input.slot];
    if (target == nullptr || target->prepared != camera::FrameId{input.source_generation, input.source_sequence}) return false;
    target->prepared = {};
    auto* queue = target->session->queue.Get();
#if defined(NR_NEXUS_DEV_CONTROL)
    const bool compute = queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_COMPUTE;
    if (compute && target->timed_depth_fence != nullptr) {
      ID3D12CommandList* begin[]{target->timed_compute_begin.Get()};
      queue->ExecuteCommandLists(1, begin);
    }
    const auto run_start = target->timing.Active() && (!compute || target->timed_depth_fence != nullptr)
        ? xefg_stage_timing::Qpc() : 0;
#endif
    const bool first_failure = target->session->error.empty();
    if (!target->session->RunQueued(target->binding)) {
      // The guide list already contains the plane. The caller still fences
      // work the failed run may have submitted for this slot.
      if (first_failure) {
        const auto message = "[" NR_NEXUS_NAME "] DA2 on-queue inference failed; using plane: " + target->session->error + '\n';
        OutputDebugStringA(message.c_str());
      }
      return false;
    }
    target->session->error.clear();
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto run_end = run_start != 0 ? xefg_stage_timing::Qpc() : 0;
#endif
    ID3D12CommandList* lists[]{target->convert.Get()};
    queue->ExecuteCommandLists(1, lists);
#if defined(NR_NEXUS_DEV_CONTROL)
    target->timing.RecordCpu(run_start, run_end);
    if (compute && target->timed_depth_fence != nullptr) {
      target->timing.Submitted(target->timed_depth_fence, target->timed_depth_value,
                               input.source_generation, input.source_sequence);
    }
#endif
    *result = {.motion = outputs[input.slot].motion.texture.Get(), .depth = target->depth.texture.Get(),
               .reference_sequence = target->reference_sequence};
    if (target->writes_coverage) {
      outputs[input.slot].coverage_depth = result->depth;
    }
    return true;
  }

  DepthCoverage ReadDepthCoverage(const OutputDx12& guide, ID3D12Fence* fence, uint64_t value) const {
    if (fence == nullptr || value == 0 || guide.depth == nullptr || !guide.depth_ready) return DepthCoverage::UNAVAILABLE;
    for (const auto& output : outputs) {
      if (output.coverage_depth != guide.depth || output.feedback == nullptr
          || output.feedback_generation != guide.source_generation || output.feedback_sequence != guide.source_sequence) continue;
      const auto completed = fence->GetCompletedValue();
      if (completed == UINT64_MAX) return DepthCoverage::UNAVAILABLE;
      if (completed < value) return DepthCoverage::PENDING;
      const D3D12_RANGE read{DEPTH_COVERAGE_OFFSET, DEPTH_COVERAGE_OFFSET + sizeof(uint32_t)};
      const D3D12_RANGE unchanged{0, 0};
      void* mapped = nullptr;
      if (FAILED(output.feedback->Map(0, &read, &mapped))) {
        return DepthCoverage::UNAVAILABLE;
      }
      const auto* fields = static_cast<const uint32_t*>(mapped);
      const auto coverage = (fields[DEPTH_COVERAGE_OFFSET / sizeof(uint32_t)] == 0
                                 ? DepthCoverage::FULL : DepthCoverage::INCOMPLETE);
      output.feedback->Unmap(0, &unchanged);
      return coverage;
    }
    return DepthCoverage::UNAVAILABLE;
  }

  ~Context() {
    if (anchor_worker != nullptr) {
      {
        std::unique_lock lock(anchor_worker->mutex);
        anchor_worker->stopping = true;
      }
      anchor_worker->condition.notify_one();
    }
    if (created) ffxOpticalflowContextDestroy(&optical_flow);
  }

  bool Initialize(const CreateDx12& info, bool native_only = false) {
    device = info.device;
    width = info.width;
    height = info.height;
    analysis_width = info.analysis_width;
    analysis_height = info.analysis_height;
    format = info.format;
    estimate_depth = info.estimate_depth && !native_only;
    body_only = info.body_only;
    normalize_native_depth = info.normalize_native_depth;
    depth_width = (info.depth_width != 0 ? info.depth_width : width);
    depth_height = (info.depth_height != 0 ? info.depth_height : height);
    D3D12_DESCRIPTOR_RANGE ranges[2]{
        {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 20, .BaseShaderRegister = 0},
        {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = 6, .BaseShaderRegister = 0}};
    D3D12_ROOT_PARAMETER parameters[3]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants = {.ShaderRegister = 0, .Num32BitValues = 36};
    for (uint32_t index = 0; index < 2; ++index) {
      parameters[index + 1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
      parameters[index + 1].DescriptorTable = {.NumDescriptorRanges = 1, .pDescriptorRanges = &ranges[index]};
    }
    const D3D12_STATIC_SAMPLER_DESC sampler{.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
                                            .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                            .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                            .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                            .MaxLOD = D3D12_FLOAT32_MAX};
    const D3D12_ROOT_SIGNATURE_DESC signature{.NumParameters = 3, .pParameters = parameters, .NumStaticSamplers = 1, .pStaticSamplers = &sampler};
    ComPtr<ID3DBlob> blob;
    if (FAILED(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr))
        || FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)))) return false;
    const D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_description{.pRootSignature = root.Get(),
                                                                 .CS = {.pShaderBytecode = info.guides_shader.data, .BytecodeLength = info.guides_shader.size}};
    if (FAILED(device->CreateComputePipelineState(&pipeline_description, IID_PPV_ARGS(&pipeline)))) return false;
    const D3D12_DESCRIPTOR_HEAP_DESC heap_description{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
                                                      .NumDescriptors = RING_SIZE * (body_only ? 1u : PASSES_PER_SOURCE) * DESCRIPTORS_PER_PASS,
                                                      .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    if (FAILED(device->CreateDescriptorHeap(&heap_description, IID_PPV_ARGS(&descriptors)))) return false;
    descriptor_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    if (body_only) return true;
    for (auto& source : source_color) {
      if (!source.Create(device.Get(), width, height, format, false)) return false;
    }
    FfxOpticalflowSharedResourceDescriptions shared{};
    if (!native_only) {
      for (auto& analysis : analysis_color) {
        if (!analysis.Create(device.Get(), analysis_width, analysis_height, DXGI_FORMAT_R16G16B16A16_FLOAT, true)) return false;
      }
      scratch.resize(ffxGetScratchMemorySizeDX12(1));
      if (ffxGetInterfaceDX12(&backend, device.Get(), scratch.data(), scratch.size(), 1) != FFX_OK) return false;
      FfxOpticalflowContextDescription description{.backendInterface = backend, .flags = 0, .resolution = {analysis_width, analysis_height}};
      if (ffxOpticalflowContextCreate(&optical_flow, &description) != FFX_OK) return false;
      created = true;
      if (ffxOpticalflowGetSharedResourceDescriptions(&optical_flow, &shared) != FFX_OK) return false;
      // FidelityFX updates the scene-cut bit history in place on the ordered estimator queue.
      if (!scene_change.Create(device.Get(), shared.opticalFlowSCD.resourceDescription.width,
                               shared.opticalFlowSCD.resourceDescription.height,
                               ffxGetDX12FormatFromSurfaceFormat(shared.opticalFlowSCD.resourceDescription.format), true)) return false;
    }
    const D3D12_HEAP_PROPERTIES feedback_heap{.Type = D3D12_HEAP_TYPE_READBACK};
    const D3D12_RESOURCE_DESC feedback_desc{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                            .Width = 32,
                                            .Height = 1,
                                            .DepthOrArraySize = 1,
                                            .MipLevels = 1,
                                            .SampleDesc = {1, 0},
                                            .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    for (auto& output : outputs) {
      if (!output.motion.Create(device.Get(), depth_width, depth_height, DXGI_FORMAT_R16G16_FLOAT, true)
          || ((estimate_depth || normalize_native_depth) && !output.depth.Create(device.Get(), depth_width, depth_height, DXGI_FORMAT_R16_FLOAT, true))
          || !output.confidence.Create(device.Get(), depth_width, depth_height, DXGI_FORMAT_R16_FLOAT, true)
          || (!native_only && (!output.vectors.Create(device.Get(), shared.opticalFlowVector.resourceDescription.width,
                                                      shared.opticalFlowVector.resourceDescription.height,
                                                      ffxGetDX12FormatFromSurfaceFormat(shared.opticalFlowVector.resourceDescription.format), true)
                               || !output.alignment.Create(device.Get(), 256)))
          || (estimate_depth && FAILED(device->CreateCommittedResource(&feedback_heap, D3D12_HEAP_FLAG_NONE, &feedback_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&output.feedback))))) return false;
    }
    if (!native_only && info.asset_directory != nullptr) {
      assets = info.asset_directory;
    }
    return true;
  }

  Result StageMedia(const StageMediaDx12& input, StagedMediaDx12* staged) {
    *staged = {};
    if constexpr (!DA2_RESEARCH_BUILD) return Result::UNSUPPORTED;
    if (body_only || !estimate_depth || assets.empty()) return Result::UNSUPPORTED;
    const bool probe = input.color == nullptr && input.available == nullptr && input.available_value == 0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const auto valid_image = [](const MediaImageDx12& image) {
      return image.left < image.width && image.top < image.height && image.visible_width != 0 && image.visible_height != 0
             && image.visible_width <= image.width - image.left && image.visible_height <= image.height - image.top;
    };
    const auto compatible = [](const MediaImageDx12& image) {
      switch (image.space) {
        case DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709:
          return image.format == DXGI_FORMAT_R8G8B8A8_UNORM || image.format == DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020:
          return image.format == DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709:
          return image.format == DXGI_FORMAT_R16G16B16A16_FLOAT;
        default:
          return false;
      }
    };
    if ((!probe && (input.color == nullptr || input.available == nullptr || input.available_value == 0 || input.available_value == UINT64_MAX))
        || input.ticket.producer == 0 || input.ticket.epoch == 0 || input.ticket.sample == 0 || input.ticket.owner == 0
        || input.deadline_qpc <= now.QuadPart
        || input.retain_until_qpc < input.deadline_qpc
        || !valid_image(input.analysis) || !valid_image(input.target) || !compatible(input.analysis) || !compatible(input.target)
        || input.target.width != width || input.target.height != height || input.target.format != format
        || input.analysis.space != input.target.space || input.analysis.visible_width != input.target.visible_width
        || input.analysis.visible_height != input.target.visible_height) return Result::INVALID_INPUT;
    if (!stage_refresh.load(std::memory_order_relaxed)) return Result::WARMING;
    if (!probe) {
      const auto description = input.color->GetDesc();
      ComPtr<ID3D12Device> color_device;
      ComPtr<ID3D12Device> fence_device;
      if (description.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || description.DepthOrArraySize != 1
          || description.MipLevels != 1 || description.SampleDesc.Count != 1
          || (description.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0
          || description.Width != input.analysis.width || description.Height != input.analysis.height
          || description.Format != input.analysis.format || FAILED(input.color->GetDevice(IID_PPV_ARGS(&color_device)))
          || FAILED(input.available->GetDevice(IID_PPV_ARGS(&fence_device)))
          || color_device.Get() != device.Get() || fence_device.Get() != device.Get()) return Result::INVALID_INPUT;
    }
    auto* worker = stage_worker.load(std::memory_order_acquire);
    if (worker == nullptr) return Result::WARMING;
    std::unique_lock lock(worker->mutex, std::try_to_lock);
    if (!lock.owns_lock() || !worker->initialized || worker->busy || worker->recording_mask != 0
        || worker->media_running || worker->media_pending.has_value()) return Result::WARMING;
    if (worker->stopping || worker->media_retired == nullptr) return Result::UNSUPPORTED;
    if (worker->last_media == input.ticket) return Result::INVALID_INPUT;
    worker->ExpireMedia(now.QuadPart);
    if (worker->media_ready != nullptr) return Result::WARMING;
    if (probe) return Result::READY;
    worker->last_media = input.ticket;
    const auto retire = ++worker->media_retire_value;
    worker->media_pending.emplace(MediaPreparation{.color = input.color, .available = input.available,
        .available_value = input.available_value, .ticket = input.ticket, .analysis = input.analysis,
        .target = input.target, .deadline_qpc = input.deadline_qpc, .retain_until_qpc = input.retain_until_qpc,
        .retired_value = retire});
    worker->media_needs_slot.store(true, std::memory_order_relaxed);
    *staged = {.retired = worker->media_retired.Get(), .retired_value = retire};
    lock.unlock();
    worker->condition.notify_one();
    return Result::READY;
  }

  void RetireMedia(uint64_t owner) {
    auto* worker = stage_worker.load(std::memory_order_acquire);
    if (worker == nullptr) return;
    {
      std::unique_lock lock(worker->mutex);
      if (worker->last_media.owner != owner) return;
      // The worker still owns any queued/in-flight read until its completion
      // fence. Only its eligibility to publish (or keep) an anchor is revoked.
      worker->last_media = {};
      worker->media_ready.reset();
    }
    worker->condition.notify_one();
  }

  std::array<float, 4> SourceVisible(const FrameDx12& input) const {
    const bool cropped = input.visible_width != 0 && input.visible_height != 0
                         && input.visible_x < width && input.visible_y < height
                         && input.visible_width <= width - input.visible_x && input.visible_height <= height - input.visible_y;
    return {static_cast<float>(cropped ? input.visible_width : width) / width,
            static_cast<float>(cropped ? input.visible_height : height) / height,
            (cropped ? static_cast<float>(input.visible_x) / width : 0.f),
            (cropped ? static_cast<float>(input.visible_y) / height : 0.f)};
  }

  NvofMotionStage::Constants NvofConstants(const FrameDx12& input, const std::array<float, 4>& visible) const {
    const auto& shape = nvof_motion->optical_flow.configuration;
    return {.guide_width = depth_width, .guide_height = depth_height,
            .analysis_width = shape.width, .analysis_height = shape.height,
            .transfer_function = GuideTransfer(input.color_space),
            .visible_x = visible[0], .visible_y = visible[1], .offset_x = visible[2], .offset_y = visible[3]};
  }

  Result StageNvof(const StageNvofDx12& request, NvofOutcomeDx12* outcome,
                   const NvofTuningDx12& tuning = {}, NvofSettingsReceiptDx12* settings = nullptr,
                   const AnalysisExtent* explicit_extent = nullptr, DeviceIdentityDx12 identify_device = nullptr,
                   bool defer_wait = false) {
    const auto& input = *request.source;
    const auto finish = [&](Result result, const char* reason = nullptr) {
      *outcome = {.result = result, .reason = reason};
      return result;
    };
    if (input.color == nullptr || input.source_generation == 0 || input.source_sequence == 0 || input.slot >= RING_SIZE
        || request.queue == nullptr || request.queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT
        || ((request.source_fence != nullptr) != (request.source_value != 0)) || request.source_value == UINT64_MAX
        || request.shader.data == nullptr || request.shader.size == 0 || body_only) {
      return finish(Result::INVALID_INPUT, "nvof_invalid_source");
    }
    if (input.native_motion != nullptr
        && (!input.motion_includes_jitter || (input.native_jitter_known && std::isfinite(input.native_jitter_u)
                                               && std::isfinite(input.native_jitter_v)))) {
      return finish(Result::UNSUPPORTED, "native_motion_preferred");
    }
    const auto desc = input.color->GetDesc();
    ComPtr<ID3D12Device> queue_device;
    ComPtr<ID3D12Device> color_device;
    // ReShade can return its device face for a resource owned by our native device.
    const auto same_device = [&](IUnknown* candidate) {
      if (candidate == device.Get()) return candidate != nullptr;
      if (candidate == nullptr || identify_device == nullptr) return false;
      const auto* expected = identify_device(device.Get());
      return expected != nullptr && identify_device(candidate) == expected;
    };
    if (desc.Width != width || desc.Height != height || desc.Format != format || desc.SampleDesc.Count != 1
        || FAILED(request.queue->GetDevice(IID_PPV_ARGS(&queue_device)))
        || FAILED(input.color->GetDevice(IID_PPV_ARGS(&color_device)))
        || !same_device(queue_device.Get()) || !same_device(color_device.Get())) {
      return finish(Result::INVALID_INPUT, "nvof_source_device_or_shape");
    }
    nvof::Preset preset;
    switch (request.quality) {
      case NvofQuality::QUALITY: preset = nvof::Preset::SLOW; break;
      case NvofQuality::BALANCED: preset = nvof::Preset::MEDIUM; break;
      case NvofQuality::SPEED: preset = nvof::Preset::FAST; break;
      default: return finish(Result::INVALID_INPUT, "nvof_invalid_preset");
    }
    const NvofWorkset selection{
        .quality = request.quality,
        .extent = (explicit_extent != nullptr ? *explicit_extent : settings != nullptr
            ? MotionAnalysisExtent(width, height, tuning.analysis_width_limit)
            : AnalysisExtent{.width = analysis_width, .height = analysis_height}),
        .grid = tuning.output_grid, .temporal_hints = tuning.temporal_hints,
        .fit_device_extent = explicit_extent != nullptr};
    if (selection.extent.width == 0 || selection.extent.height == 0
        || selection.extent.width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
        || selection.extent.height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION
        || (selection.grid != 1 && selection.grid != 2 && selection.grid != 4)) {
      return finish(Result::INVALID_INPUT, "nvof_invalid_tuning");
    }
    const auto read_settings = [](const NvofMotionStage& owner) {
      const auto& caps = owner.optical_flow.capabilities;
      const auto& config = owner.optical_flow.configuration;
      const auto applied = owner.ActiveGrid();
      return NvofSettingsReceiptDx12{
          .supported_grids = owner.SupportedGridMask(), .initialized_grid = applied,
          .input = (applied != 0 ? AnalysisExtent{.width = config.width, .height = config.height} : AnalysisExtent{}),
          .minimum = {.width = caps.minimum_width, .height = caps.minimum_height},
          .maximum = {.width = caps.maximum_width, .height = caps.maximum_height}, .temporal_hints = config.temporal_hints};
    };
    if (nvof_motion != nullptr && nvof_configuration != selection) {
      if (!nvof_motion->Idle()) {
        if (settings != nullptr) *settings = read_settings(*nvof_motion);
        return finish(Result::UNSUPPORTED, "nvof_previous_settings_retiring");
      }
      nvof_motion.reset();
      nvof_configuration.reset();
    }
    if (nvof_unavailable == selection) {
      if (settings != nullptr) *settings = nvof_failed_settings;
      return finish(Result::UNSUPPORTED, nvof_unavailable_reason);
    }
    if (nvof_motion == nullptr) {
      auto candidate = std::make_unique<NvofMotionStage>();
      if (!candidate->Initialize(device.Get(), selection.extent.width, selection.extent.height,
                                 request.shader, preset, selection.grid, selection.temporal_hints, selection.fit_device_extent)) {
        nvof_unavailable = selection;
        nvof_failed_settings = read_settings(*candidate);
        if (settings != nullptr) *settings = nvof_failed_settings;
        nvof_unavailable_reason = candidate->optical_flow.failure_reason;
        if (nvof_unavailable_reason == nullptr) nvof_unavailable_reason = "nvof_conversion_unavailable";
        return finish(Result::UNSUPPORTED, nvof_unavailable_reason);
      }
      nvof_unavailable.reset();
      nvof_configuration = selection;
      nvof_motion = std::move(candidate);
    }
    if (settings != nullptr) *settings = read_settings(*nvof_motion);
    auto& captured = source_color[1u - previous_source];
    const auto result = nvof_motion->Stage(request, NvofConstants(input, SourceVisible(input)),
                                           format, captured.texture.Get(), &captured.state, defer_wait);
    return finish(result, result == Result::FAILED ? "nvof_submission_unavailable" : nullptr);
  }

  bool EnableCamera(const Shader& shader, CameraDeviceIdentityDx12 identity = nullptr) {
    if (camera_gather != nullptr) return true;
    if (shader.data == nullptr || shader.size == 0) return false;
    auto gather = std::make_unique<camera::D3D12Gather>();
    if (!gather->Initialize(device.Get(), {static_cast<const std::byte*>(shader.data), shader.size}, identity)) return false;
    camera_tracker = std::make_unique<camera::Tracker>();
    camera_gather = std::move(gather);
    return true;
  }

  void RecoverCameraPredecessor(camera::FrameId previous, const CameraSample& current, bool missed_only) {
    if (previous.sequence == 0 || camera_tracker->HasAnchor(previous, current.width, current.height)) return;
    for (uint32_t i = 0; i < camera_samples.size(); ++i) {
      auto& sample = camera_samples[i];
      if (sample.frame != previous || sample.contains_estimated_depth || (missed_only && !sample.missed_cutoff)
          || sample.x != current.x || sample.y != current.y
          || sample.width != current.width || sample.height != current.height) continue;
      camera::SampleBatch completed;
      const auto outcome = camera_gather->Read(i, previous, &completed);
      if (outcome != camera::Readback::PENDING) sample = {};
      if (outcome == camera::Readback::READY && completed.current_depth == CameraSampleDepthDx12::NATIVE_DEVICE
          && completed.previous_depth == CameraSampleDepthDx12::NATIVE_DEVICE) {
        camera_tracker->RecoverCompletedPredecessor(previous, {.previous = completed.previous,
            .current = completed.current, .width = current.width, .height = current.height,
            .samples = completed.tracks}, {});
      }
      return;
    }
  }

  bool ReadCameraSamples(uint64_t epoch, uint64_t before_sequence, CameraSamplesDx12* output) const {
    return camera_gather != nullptr && camera_gather->Peek(epoch, before_sequence, output);
  }

  bool ReadCamera(uint64_t epoch, uint64_t source_sequence, CameraEstimateDx12* output,
                  CameraReadStatusDx12* status = nullptr, CameraDepthMapDx12* depth_map = nullptr) {
    using Stage = CameraReadStageDx12;
    if (status != nullptr) *status = {};
    if (depth_map != nullptr) *depth_map = {};
    const auto finish = [&](Stage stage) {
      if (status != nullptr) status->stage = stage;
      return stage == Stage::READY;
    };
    if (output == nullptr || epoch == 0 || source_sequence == 0) return finish(Stage::INVALID_INPUT);
    if (camera_gather == nullptr || camera_tracker == nullptr) return finish(Stage::DISABLED);
    if (confirmed_camera.epoch == epoch && confirmed_camera.sequence == source_sequence) {
      *output = confirmed_camera;
      return finish(Stage::READY);
    }
    const camera::FrameId expected{.epoch = epoch, .sequence = source_sequence};
    for (uint32_t i = 0; i < camera_samples.size(); ++i) {
      auto& sample = camera_samples[i];
      if (sample.frame != expected) continue;
      camera::SampleBatch batch;
#if defined(NR_NEXUS_DEV_CONTROL)
      camera::D3D12Gather::ReadPoint point;
      const bool trace_camera = xefg_stage_timing::Enabled();
      const auto state = camera_gather->Read(i, expected, &batch, trace_camera ? &point : nullptr);
      if (trace_camera) {
        TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGCameraReadPoint", TraceLoggingLevel(5),
            TraceLoggingUInt64(epoch, "Epoch"), TraceLoggingUInt64(source_sequence, "Sequence"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Producer"), TraceLoggingUInt32(i, "Slot"),
            TraceLoggingUInt64(reinterpret_cast<uintptr_t>(point.fence), "Fence"),
            TraceLoggingUInt64(point.value, "ExpectedValue"), TraceLoggingUInt64(point.completed, "CompletedValue"),
            TraceLoggingUInt32(static_cast<uint32_t>(state), "Readback"));
      }
#else
      const auto state = camera_gather->Read(i, expected, &batch);
#endif
      if (state == camera::Readback::PENDING) {
        if (sample.contains_estimated_depth) return finish(Stage::ESTIMATED_DEPTH_NOT_CURRENT_VIEW);
        sample.missed_cutoff = true;
        return finish(Stage::PENDING);
      }
      const auto actual = sample;
      sample = {};
      switch (state) {
        case camera::Readback::NOT_RECORDED: return finish(Stage::NO_MATCHING_SAMPLE);
        case camera::Readback::WRONG_FRAME: return finish(Stage::WRONG_FRAME);
        case camera::Readback::FAILED: return finish(Stage::READBACK_FAILED);
        case camera::Readback::READY: break;
        case camera::Readback::PENDING: return finish(Stage::PENDING);
      }
      if (batch.current != expected) return finish(Stage::WRONG_FRAME);
      if (batch.current_depth != batch.previous_depth) return finish(Stage::ESTIMATED_DEPTH_NOT_CURRENT_VIEW);
      const bool estimated = (batch.current_depth == CameraSampleDepthDx12::ESTIMATED_RELATIVE_INVERSE);
      if (!estimated) {
        RecoverCameraPredecessor(batch.previous, actual, false);
      }
      const auto solved = camera_tracker->Solve({.previous = batch.previous, .current = batch.current,
          .width = actual.width, .height = actual.height, .samples = batch.tracks, .relative_inverse_depth = estimated});
      if (status != nullptr) {
        using Fit = CameraFitCodeDx12;
        using Code = camera::ResultCode;
        switch (solved.code) {
          case Code::READY: status->fit_code = Fit::READY; break;
          case Code::NO_PAIR: status->fit_code = Fit::NO_PAIR; break;
          case Code::TOO_FEW_MATCHES: status->fit_code = Fit::TOO_FEW_MATCHES; break;
          case Code::DEGENERATE_GEOMETRY: status->fit_code = Fit::DEGENERATE_GEOMETRY; break;
          case Code::UNOBSERVABLE_CALIBRATION: status->fit_code = Fit::UNOBSERVABLE_CALIBRATION; break;
          case Code::NON_RIGID_GEOMETRY: status->fit_code = Fit::NON_RIGID_GEOMETRY; break;
          case Code::INCONSISTENT_PROJECTION:
            switch (solved.projection_failure) {
              case camera::ProjectionFailure::MEASURED_PARAMETERS: status->fit_code = Fit::INVALID_MEASURED_PROJECTION; break;
              case camera::ProjectionFailure::ESTIMATED_INVERSE_GAUGE: status->fit_code = Fit::ESTIMATED_DEPTH_GAUGE; break;
              case camera::ProjectionFailure::CLIP_PARAMETERS: status->fit_code = Fit::INVALID_CLIP_PROJECTION; break;
              case camera::ProjectionFailure::RELATIVE_DEPTH_NOT_CURRENT_VIEW:
                status->fit_code = Fit::RELATIVE_DEPTH_NOT_CURRENT_VIEW;
                break;
              default: status->fit_code = Fit::INCONSISTENT_PROJECTION; break;
            }
            break;
          case Code::HELD_OUT_MISMATCH: status->fit_code = Fit::HELD_OUT_MISMATCH; break;
        }
        status->fit_matches = solved.fit_matches;
        status->fit_inliers = solved.fit_inliers;
        status->held_out_matches = solved.held_out_matches;
        status->held_out_inliers = solved.held_out_inliers;
        status->held_out_p80_px = solved.held_out_p80_px;
        status->held_out_p80_depth = solved.held_out_p80_depth;
      }
      if (estimated) return finish(Stage::ESTIMATED_DEPTH_NOT_CURRENT_VIEW);
      if (!solved) return finish(Stage::FIT_REJECTED);
      if (solved.frame != expected) return finish(Stage::WRONG_FRAME);
      // A fitted projection for native depth must agree with the existing
      // device-depth domain in both frames. There is no calibrated substitute.
      if (solved.device_depth.Needed() || solved.previous_device_depth.Needed()) {
        camera_tracker->Reset();
        return finish(Stage::DEPTH_DOMAIN_REJECTED);
      }
      std::copy(solved.view.begin(), solved.view.end(), confirmed_camera.view);
      std::copy(solved.projection.begin(), solved.projection.end(), confirmed_camera.projection);
      confirmed_camera.epoch = epoch;
      confirmed_camera.sequence = source_sequence;
      confirmed_camera.visible_x = actual.x;
      confirmed_camera.visible_y = actual.y;
      confirmed_camera.visible_width = actual.width;
      confirmed_camera.visible_height = actual.height;
      confirmed_camera.reset_history = solved.reset_history;
      *output = confirmed_camera;
      return finish(Stage::READY);
    }
    if (camera::SampleFrameId(previous_camera_input) == expected
        && previous_camera_input.depth == CameraSampleDepthDx12::ESTIMATED_RELATIVE_INVERSE) {
      return finish(Stage::ESTIMATED_DEPTH_NOT_CURRENT_VIEW);
    }
    return finish(camera_resource_mismatch == expected ? Stage::GATHER_RESOURCE_MISMATCH : Stage::NO_MATCHING_SAMPLE);
  }

  void DiscardCamera(const FrameDx12& frame) {
    if (camera_gather == nullptr) return;
    const auto i = frame.slot % camera::D3D12Gather::SLOT_COUNT;
    const camera::FrameId exact{frame.source_generation, frame.source_sequence};
    if (camera_samples[i].frame == exact) {
      camera_gather->Discard(i, exact);
      camera_samples[i] = {};
    }
  }
  void CommitCamera(const SubmittedDx12& submitted, bool early = false) {
    if (camera_gather == nullptr) return;
    const auto i = submitted.slot % camera::D3D12Gather::SLOT_COUNT;
    const camera::FrameId actual{submitted.source_generation, submitted.source_sequence};
    if (camera_samples[i].frame != actual) return;
    const bool bound = camera_gather->Submitted(i, actual, submitted.fence, submitted.value);
#if defined(NR_NEXUS_DEV_CONTROL)
    if (bound && xefg_stage_timing::Enabled()) {
      TraceLoggingWrite(xefg_stage_timing::Provider(), "StandaloneXeFGCameraSubmitted", TraceLoggingLevel(5),
          TraceLoggingUInt64(actual.epoch, "Epoch"), TraceLoggingUInt64(actual.sequence, "Sequence"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Producer"), TraceLoggingUInt32(i, "Slot"),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(submitted.fence), "Fence"),
          TraceLoggingUInt64(submitted.value, "ExpectedValue"), TraceLoggingBool(early, "Early"));
    }
#endif
    if (!early && (bound || camera_gather->HasSubmission(i, actual)) && actual.sequence > 1
        && !camera_samples[i].contains_estimated_depth) {
      // A completed predecessor may contribute calibration, never its pose.
      RecoverCameraPredecessor({actual.epoch, actual.sequence - 1}, camera_samples[i], true);
    }
  }

  void Commit(const SubmittedDx12& submitted) {
    const camera::FrameId frame_id{submitted.source_generation, submitted.source_sequence};
    if (amd_workspace != nullptr && amd_workspace->recording == frame_id) {
      amd_workspace->last_use_fence = submitted.fence;
      amd_workspace->last_use_value = submitted.value;
      amd_workspace->recording = {};
    }
    if (amd_retry_frame == frame_id) {
      amd_retry_fence = submitted.fence;
      amd_retry_value = submitted.value;
    }
#if defined(NR_NEXUS_DEV_CONTROL)
    if (standalone_estimates[submitted.slot] != nullptr
        && standalone_estimates[submitted.slot]->session->queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
      standalone_estimates[submitted.slot]->timing.Submitted(
          submitted.fence, submitted.value, submitted.source_generation, submitted.source_sequence);
    }
#endif
    CommitCamera(submitted);
    if (nvof_motion != nullptr) {
      nvof_motion->Commit(submitted);
    }
    auto& output = outputs[submitted.slot];
    if (output.amd_flow.product_id != 0 && output.amd_flow.source_generation == submitted.source_generation
        && output.amd_flow.source_sequence == submitted.source_sequence) {
      output.amd_status.Commit(submitted);
    }
    if (output.feedback_generation == submitted.source_generation && output.feedback_sequence == submitted.source_sequence) {
      output.feedback_fence = submitted.fence;
      output.feedback_value = submitted.value;
    }
    if (output.media_anchor && output.anchor != nullptr && generation == submitted.source_generation
        && sequence == submitted.source_sequence && output.anchor->generation == generation
        && output.anchor->sequence == sequence) {
      verified_media_anchor = output.anchor;
      requested_anchor = sequence;
      stage_refresh.store(false, std::memory_order_relaxed);
      output.media_anchor = false;
    }
    auto anchor = std::move(pending_anchors[submitted.slot]);
    if (anchor == nullptr || anchor_worker == nullptr) return;
    {
      std::unique_lock lock(anchor_worker->mutex);
      anchor_worker->recording_mask &= ~(1u << submitted.slot);
      if (anchor_worker->stopping || anchor->generation != submitted.source_generation
          || anchor->sequence != submitted.source_sequence) return;
      anchor->producer_fence = submitted.fence;
      anchor->producer_value = submitted.value;
      anchor_worker->pending = std::move(anchor);
      anchor_worker->busy = true;
    }
    anchor_worker->condition.notify_one();
  }


  bool AmdFlowResourcesReady(const FrameDx12& input) {
    if (amd_retry_frame == camera::FrameId{}) return true;
    const bool aged = amd_retry_frame.epoch != input.source_generation
        || (input.source_sequence > amd_retry_frame.sequence && input.source_sequence - amd_retry_frame.sequence >= RING_SIZE);
    const auto retired = (amd_retry_fence != nullptr ? amd_retry_fence->GetCompletedValue() : 0);
    if (!aged || retired == UINT64_MAX || retired < amd_retry_value) return false;
    if (amd_setup_failure == AmdFlowFallback::RESOURCES_UNAVAILABLE) amd_setup_failure = AmdFlowFallback::NONE;
    amd_retry_fence.Reset();
    amd_retry_frame = {};
    amd_retry_value = 0;
    return true;
  }

  enum class GuideWork { ESTIMATION_ALLOWED, NATIVE_ONLY };

  Result Record(const FrameDx12& input, OutputDx12* result, const MediaTicketDx12* confirmed_media = nullptr,
                MotionSourceDx12* motion_source = nullptr, AmdFlowRefinement refinement = AmdFlowRefinement::STANDARD,
                AmdFlowReceiptDx12* flow_receipt = nullptr, bool asynchronous_receipt = false,
                StandaloneDepthPrefixDx12* depth_prefix = nullptr,
                std::optional<DepthPolicy> depth_policy = std::nullopt, bool resolve_depth = false,
                GuideWork guide_work = GuideWork::ESTIMATION_ALLOWED) {
    const bool allow_estimation = guide_work == GuideWork::ESTIMATION_ALLOWED;
    const bool prepare_standalone = std::exchange(standalone_estimate_requested, false);
    if (motion_source != nullptr) *motion_source = MotionSourceDx12::UNAVAILABLE;
    if (input.commands == nullptr || input.color == nullptr || input.slot >= RING_SIZE) return Result::INVALID_INPUT;
    if (allow_estimation && !created && !body_only) return Result::UNSUPPORTED;
    const auto color_description = input.color->GetDesc();
    if (color_description.Width != width || color_description.Height != height || color_description.Format != format) return Result::INVALID_INPUT;
    const auto visible = SourceVisible(input);
    const bool cropped = input.visible_width != 0 && input.visible_height != 0
                         && input.visible_x < width && input.visible_y < height
                         && input.visible_width <= width - input.visible_x && input.visible_height <= height - input.visible_y;
    const float visible_width = static_cast<float>(cropped ? input.visible_width : width);
    const float visible_height = static_cast<float>(cropped ? input.visible_height : height);
    const auto transfer_function = GuideTransfer(input.color_space);
    if (body_only) {
      if (input.media_body.sample == 0 || input.media_body.resource == 0
          || (color_description.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0) return Result::INVALID_INPUT;
      auto& output = outputs[input.slot];
      constexpr size_t bytes = 64 * sizeof(float);
      if (output.body_readback == nullptr) {
        const D3D12_HEAP_PROPERTIES heap{.Type = D3D12_HEAP_TYPE_READBACK};
        const D3D12_RESOURCE_DESC description{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                              .Width = bytes,
                                              .Height = 1,
                                              .DepthOrArraySize = 1,
                                              .MipLevels = 1,
                                              .SampleDesc = {1, 0},
                                              .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
        if (!output.alignment.Create(device.Get(), bytes)
            || FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                      D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&output.body_readback)))) return Result::FAILED;
      }
      const auto base = input.slot * DESCRIPTORS_PER_PASS;
      const auto cpu_start = descriptors->GetCPUDescriptorHandleForHeapStart();
      const auto gpu_start = descriptors->GetGPUDescriptorHandleForHeapStart();
      const auto cpu = [&](uint32_t index) { return D3D12_CPU_DESCRIPTOR_HANDLE{cpu_start.ptr + (base + index) * descriptor_size}; };
      const auto gpu = [&](uint32_t index) { return D3D12_GPU_DESCRIPTOR_HANDLE{gpu_start.ptr + (base + index) * descriptor_size}; };
      const D3D12_SHADER_RESOURCE_VIEW_DESC source_view{.Format = format,
                                                        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                                                        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                                        .Texture2D = {.MipLevels = 1}};
      const D3D12_UNORDERED_ACCESS_VIEW_DESC body_view{.Format = DXGI_FORMAT_R32_TYPELESS,
                                                       .ViewDimension = D3D12_UAV_DIMENSION_BUFFER,
                                                       .Buffer = {.NumElements = 64, .Flags = D3D12_BUFFER_UAV_FLAG_RAW}};
      device->CreateShaderResourceView(input.color, &source_view, cpu(0));
      device->CreateUnorderedAccessView(output.alignment.resource.Get(), nullptr, &body_view, cpu(29));
      Constants constants{.mode = 10, .transfer_function = transfer_function, .source_visible = {visible[0], visible[1], visible[2], visible[3]}};
      D3D12_RESOURCE_BARRIER source{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                    .Transition = {.pResource = input.color, .Subresource = 0, .StateBefore = input.color_state, .StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE}};
      if (source.Transition.StateBefore != source.Transition.StateAfter) input.commands->ResourceBarrier(1, &source);
      ID3D12DescriptorHeap* heaps[]{descriptors.Get()};
      input.commands->SetDescriptorHeaps(1, heaps);
      input.commands->SetComputeRootSignature(root.Get());
      input.commands->SetPipelineState(pipeline.Get());
      input.commands->SetComputeRoot32BitConstants(0, 36, &constants, 0);
      input.commands->SetComputeRootDescriptorTable(1, gpu(0));
      input.commands->SetComputeRootDescriptorTable(2, gpu(24));
      input.commands->Dispatch(1, 1, 1);
      D3D12_RESOURCE_BARRIER readback{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                      .Transition = {.pResource = output.alignment.resource.Get(), .Subresource = 0, .StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
      input.commands->ResourceBarrier(1, &readback);
      input.commands->CopyBufferRegion(output.body_readback.Get(), 0, output.alignment.resource.Get(), 0, bytes);
      if (source.Transition.StateBefore != source.Transition.StateAfter) {
        std::swap(source.Transition.StateBefore, source.Transition.StateAfter);
        input.commands->ResourceBarrier(1, &source);
      }
      std::swap(readback.Transition.StateBefore, readback.Transition.StateAfter);
      input.commands->ResourceBarrier(1, &readback);
      *result = {.result = Result::READY, .body_readback = output.body_readback.Get(), .media_body = input.media_body};
      return Result::READY;
    }
    const auto native_depth_view = input.native_depth == nullptr
        ? DXGI_FORMAT_R32_FLOAT : NativeDepthSrvFormat(input.native_depth->GetDesc());
    if (native_depth_view == DXGI_FORMAT_UNKNOWN) return Result::INVALID_INPUT;
    if (input.source_generation == 0 || input.source_sequence == 0) return Result::INVALID_INPUT;
    if (input.source_generation == generation && input.source_sequence == sequence) {
      if (!allow_estimation && !previous_native_only) return Result::UNSUPPORTED;
      const auto& receipt = receipts[previous_slot];
      if (receipt.source_generation == generation && receipt.source_sequence == sequence) {
        *result = receipt;
        const auto& cached = outputs[previous_slot];
        if (motion_source != nullptr && (receipt.motion_ready || (flow_receipt != nullptr
            && cached.amd_flow.write_status == AmdFlowWriteStatus::WARMING))) {
          *motion_source = cached.motion_source;
        }
        if (flow_receipt != nullptr) {
          *flow_receipt = cached.amd_flow;
          AmdFlowCompletionDx12 completion;
          const auto state = QueryAmdFlowCompletion(flow_receipt->product_id, &completion);
          ApplyAmdFlowObservation(flow_receipt, state, completion);
        }
        return receipt.result;
      }
      return Result::INVALID_INPUT;
    }
    // A jittered motion field needs both offsets before it becomes an
    // unjittered source guide. When metadata is absent, use the visible
    // color pair for this consumer; NR retains its own raw native contract.
    const bool jitter_known = input.native_jitter_known && std::isfinite(input.native_jitter_u)
                              && std::isfinite(input.native_jitter_v);
    auto* native_motion = (!input.motion_includes_jitter || jitter_known ? input.native_motion : nullptr);
    if (!allow_estimation && native_motion == nullptr && input.native_depth == nullptr) return Result::UNSUPPORTED;
    const bool missing_depth = allow_estimation && estimate_depth && input.want_estimated_depth && input.native_depth == nullptr;
    if constexpr (!DA2_RESEARCH_BUILD) {
      if (missing_depth) depth_policy = DepthPolicy::FIXED_PLANE;
    }
    const bool infer_depth = missing_depth && depth_policy.value_or(DepthPolicy::INTERMITTENT) == DepthPolicy::INTERMITTENT;
    const bool fixed_depth = missing_depth && depth_policy == DepthPolicy::FIXED_PLANE;
    const bool current_model_depth = missing_depth && depth_policy == DepthPolicy::EVERY_FRAME;
    auto& output = outputs[input.slot];
    if (resolve_depth && infer_depth && output.resolved_depth.texture == nullptr
        && !output.resolved_depth.Create(device.Get(), depth_width, depth_height, DXGI_FORMAT_R16_FLOAT, true)) {
      return Result::FAILED;
    }
    if (infer_depth && anchor_worker == nullptr && !assets.empty()) {
      anchor_worker = std::make_shared<AnchorWorker>();
      anchor_worker->device = device;
      anchor_worker->assets = assets;
      anchor_worker->model_input = depth_model_input;
      anchor_worker->guide_root = root;
      anchor_worker->guide_pipeline = pipeline;
      if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                             reinterpret_cast<LPCWSTR>(&AnchorWorkerEntry), &anchor_worker->worker_module)) {
        auto argument = std::make_unique<std::shared_ptr<AnchorWorker>>(anchor_worker);
        if (const auto thread = CreateThread(nullptr, 0, AnchorWorkerEntry, argument.get(), 0, nullptr); thread != nullptr) {
          argument.release();
          stage_worker.store(anchor_worker.get(), std::memory_order_release);
          CloseHandle(thread);
        } else {
          FreeLibrary(anchor_worker->worker_module);
          anchor_worker->worker_module = nullptr;
          anchor_worker->error = "Depth worker creation failed";
        }
      }
    }
    if (!infer_depth) {
      // Native depth wins without entering the learned model. Keep the
      // motion sequence; its producer did not change here.
      depth_history_valid = false;
      depth_support_low = false;
      requested_anchor = 0;
      verified_media_anchor.reset();
      anchor_floor = input.source_sequence;
      depth_anchor_sequence = 0;
      depth_failure_sequence = 0;
      anchor_refresh_due = true;
    }
    const auto* staged_nvof = (allow_estimation && nvof_motion != nullptr && nvof_motion->products[input.slot].Matches(input)
        ? &nvof_motion->products[input.slot] : nullptr);
    const bool use_nvof = (native_motion == nullptr && staged_nvof != nullptr
        && (staged_nvof->result == Result::READY || staged_nvof->result == Result::WARMING));
    const bool use_amd_motion = allow_estimation && native_motion == nullptr && !use_nvof;
    const bool amd_requested = use_amd_motion && refinement == AmdFlowRefinement::HIGH;
    AmdFlowReceiptDx12 amd_flow;
    if (use_amd_motion) {
      amd_flow = {.requested = refinement, .source_generation = input.source_generation,
                  .source_sequence = input.source_sequence, .grid = {.width = analysis_width, .height = analysis_height}};
    }
    auto& flow_status = outputs[input.slot].amd_status;
#if defined(NR_NEXUS_DEV_CONTROL)
    const auto& prior_flow = outputs[input.slot].amd_flow;
    if (flow_status.product_id != 0 && prior_flow.product_id == flow_status.product_id
        && xefg_stage_timing::Enabled()) {
      AmdFlowCompletionDx12 completion;
      AmdFlowLocalWorkDx12 work;
      // The old ID is still registered. Query checks its own fence before mapping.
      const auto state = QueryAmdFlowCompletion(prior_flow.product_id, &completion, &work);
      TraceLoggingWrite(xefg_stage_timing::Provider(), "AmdFlowProducerWrite", TraceLoggingLevel(5),
          TraceLoggingUInt64(reinterpret_cast<uintptr_t>(this), "Producer"),
          TraceLoggingUInt64(prior_flow.product_id, "Product"),
          TraceLoggingUInt64(prior_flow.source_generation, "SourceEpoch"),
          TraceLoggingUInt64(prior_flow.source_sequence, "SourceSequence"),
          TraceLoggingUInt32(static_cast<uint32_t>(state), "Completion"),
          TraceLoggingUInt32(static_cast<uint32_t>(completion.actual), "Actual"),
          TraceLoggingUInt32(static_cast<uint32_t>(completion.write_status), "WriteStatus"),
          TraceLoggingUInt32(static_cast<uint32_t>(prior_flow.requested), "Requested"),
          TraceLoggingUInt32(static_cast<uint32_t>(completion.fallback == AmdFlowFallback::NONE
                                                   ? prior_flow.fallback : completion.fallback), "Fallback"),
          TraceLoggingBool(work.available, "WorkAvailable"),
          TraceLoggingBool(work.restart_requests > work.restart_admitted
                           || work.contour_requested_pixels > work.contour_admitted_pixels, "SearchBudgetExhausted"),
          TraceLoggingBool(work.local_flags != 0, "GuideBudgetExhausted"),
          TraceLoggingUInt32(work.requested_taps, "GuideTapsCharged"),
          TraceLoggingUInt32(work.admitted_revisits, "GuideRevisitsPlanned"),
          TraceLoggingUInt32(work.applied_revisit_limit, "GuideRevisitLimit"),
          TraceLoggingUInt32(prior_flow.grid.width, "GridWidth"),
          TraceLoggingUInt32(prior_flow.grid.height, "GridHeight"));
      if (work.available) {
        TraceLoggingWrite(xefg_stage_timing::Provider(), "AmdFlowLocalWrites", TraceLoggingLevel(5),
            TraceLoggingUInt64(prior_flow.product_id, "Product"),
            TraceLoggingUInt64(prior_flow.source_generation, "SourceEpoch"),
            TraceLoggingUInt64(prior_flow.source_sequence, "SourceSequence"),
            TraceLoggingUInt32(work.restart_requests, "RestartRequests"),
            TraceLoggingUInt32(work.restart_admitted, "RestartAdmitted"),
            TraceLoggingUInt32(work.contour_requested_pixels, "ContourRequestedPixels"),
            TraceLoggingUInt32(work.contour_admitted_pixels, "ContourAdmittedPixels"),
            TraceLoggingUInt32(work.requested_taps, "GuideTapsRequested"),
            TraceLoggingUInt32(work.admitted_taps, "GuideTapsAdmitted"),
            TraceLoggingUInt32(work.requested_revisits, "GuideRevisitsRequested"),
            TraceLoggingUInt32(work.admitted_revisits, "GuideRevisitsAdmitted"),
            TraceLoggingUInt32(work.executed_revisits, "GuideRevisitsExecuted"),
            TraceLoggingUInt32(work.local_flags, "GuideLimitFlags"),
            TraceLoggingUInt32(work.motion_writes, "MotionWrites"),
            TraceLoggingUInt32(work.confidence_only_writes, "ConfidenceOnlyWrites"),
            TraceLoggingUInt32(work.verified_unchanged, "VerifiedUnchanged"));
      }
    }
#endif
    flow_status.Invalidate();
    if (!amd_requested && flow_status.readback != nullptr) {
      // Record can only reuse a slot after the caller's last reader retires.
      flow_status.readback.Reset();
    }
    if (!amd_requested && amd_workspace != nullptr && amd_workspace->recording == camera::FrameId{}
        && amd_workspace->last_use_fence != nullptr) {
      const auto complete = amd_workspace->last_use_fence->GetCompletedValue();
      if (complete != UINT64_MAX && complete >= amd_workspace->last_use_value) {
        amd_workspace.reset();
      }
    }
    if (!amd_requested && amd_preparation != nullptr && amd_preparation->complete.load(std::memory_order_acquire)) {
      amd_preparation.reset();
    }
    const bool reset = input.reset || generation != input.source_generation || sequence == 0
                       || input.source_sequence != sequence + 1 || (allow_estimation && nvof_was_used != use_nvof)
                       || (depth_policy.has_value() && (visible != previous_visible || input.color_space != previous_color_space));
    auto& estimated_slot = standalone_estimates[input.slot];
    if (estimated_slot != nullptr) {
      estimated_slot->prepared = {};
    }
    std::shared_ptr<DepthSession> estimate_session;
    const bool legacy_current_depth = allow_estimation && !depth_policy.has_value() && !reset && native_motion == nullptr
        && input.native_depth == nullptr && width == depth_width && height == depth_height;
    if (prepare_standalone && current_depth != nullptr && (current_model_depth || legacy_current_depth)) {
      estimate_session = current_depth->ReadySession();
      if (estimated_slot != nullptr && estimated_slot->session != estimate_session) {
        estimated_slot.reset();
      }
    }
    const bool compute_model = estimate_session != nullptr
                               && estimate_session->queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_COMPUTE;
    const bool split_pack = compute_model && depth_prefix != nullptr && depth_prefix->commands != nullptr && !use_nvof
                            && depth_prefix->compute == estimate_session->queue.Get();
    if (compute_model && !split_pack) estimate_session.reset();
    const bool native_ready = !reset && (!input.motion_includes_jitter || previous_jitter.has_value());
    const std::array<float, 2> jitter_delta{
        (native_ready && input.motion_includes_jitter ? input.native_jitter_u - (*previous_jitter)[0] : 0.f),
        (native_ready && input.motion_includes_jitter ? input.native_jitter_v - (*previous_jitter)[1] : 0.f)};
    if (reset) {
      dispatched_sources = flow_sequence = flow_sources = 0;
      depth_history_valid = false;
      depth_support_low = false;
      requested_anchor = 0;
      verified_media_anchor.reset();
      feedback_sequence = 0;
      anchor_floor = input.source_sequence;
      depth_anchor_sequence = 0;
      depth_failure_sequence = 0;
      anchor_refresh_due = true;
    }
    if (anchor_worker != nullptr && anchor_worker->media_needs_slot.load(std::memory_order_relaxed)) {
      // Dense passes are the last GPU readers of these raw model buffers;
      // downstream consumers use the separately allocated dense output.
      for (auto& prior : outputs) {
        if (prior.anchor == nullptr || prior.feedback_fence == nullptr || prior.feedback_value == 0) continue;
        const auto completed = prior.feedback_fence->GetCompletedValue();
        if (completed != UINT64_MAX && completed >= prior.feedback_value) {
          prior.anchor.reset();
        }
      }
    }
    if (depth_anchor_sequence != 0
        && input.source_sequence - depth_anchor_sequence >= MAX_PROPAGATED_ANCHOR_AGE) {
      depth_history_valid = false;
      depth_anchor_sequence = 0;
      anchor_refresh_due = true;
    }
    for (const auto& prior : outputs) {
      if (!infer_depth || !prior.propagation_feedback || prior.feedback_fence == nullptr || prior.feedback_generation != input.source_generation
          || prior.feedback_sequence <= feedback_sequence) continue;
      const auto completed = prior.feedback_fence->GetCompletedValue();
      if (completed == UINT64_MAX || completed < prior.feedback_value) continue;
      const D3D12_RANGE read{0, 5 * sizeof(float)};
      const D3D12_RANGE unchanged{0, 0};
      float* samples = nullptr;
      if (FAILED(prior.feedback->Map(0, &read, reinterpret_cast<void**>(&samples)))) continue;
      feedback_sequence = prior.feedback_sequence;
      const auto cut_history = static_cast<uint32_t>(samples[4]);
      if (cut_history != 0) {
        // A later readback can still identify the cut on its original source frame.
        const auto distance = static_cast<uint64_t>(std::countr_zero(cut_history));
        if (distance < prior.feedback_sequence && prior.feedback_sequence - distance > anchor_floor) {
          anchor_floor = prior.feedback_sequence - distance;
          depth_history_valid = false;
          depth_anchor_sequence = 0;
          anchor_refresh_due = true;
        }
      }
      depth_support_low = (cut_history & 0x0fu) == 0 && samples[3] < 0.65f;
      if (depth_support_low && requested_anchor != 0 && input.source_sequence - requested_anchor >= EARLIEST_ANCHOR_REFRESH) {
        anchor_refresh_due = true;
      }
      prior.feedback->Unmap(0, &unchanged);
    }
    const auto current_source = 1u - previous_source;
    auto& current = source_color[current_source];
    auto& previous = source_color[previous_source];
    auto& analyzed = analysis_color[current_source];
    auto& analyzed_previous = analysis_color[previous_source];
    output.anchor.reset();
    output.media_anchor = false;
    output.feedback_fence.Reset();
    output.feedback_value = 0;
    output.feedback_generation = (infer_depth || current_model_depth ? input.source_generation : 0);
    output.feedback_sequence = input.source_sequence;
    output.coverage_depth = nullptr;
    output.propagation_feedback = infer_depth;
    if (pending_anchors[input.slot] != nullptr && anchor_worker != nullptr) {
      std::unique_lock lock(anchor_worker->mutex);
      pending_anchors[input.slot].reset();
      anchor_worker->recording_mask &= ~(1u << input.slot);
    }
    auto* const source_copy = (split_pack ? depth_prefix->commands : input.commands);
    if (split_pack) depth_prefix->recorded = true;
    if (staged_nvof == nullptr || !staged_nvof->copied) {
      current.Transition(source_copy, D3D12_RESOURCE_STATE_COPY_DEST);
      const auto transition_input = [&](D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        if (before == after) return;
        const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                             .Transition = {.pResource = input.color, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = before, .StateAfter = after}};
        source_copy->ResourceBarrier(1, &barrier);
      };
      transition_input(input.color_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
      source_copy->CopyResource(current.texture.Get(), input.color);
      transition_input(D3D12_RESOURCE_STATE_COPY_SOURCE, input.color_state);
    }
    current.Transition(source_copy, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    previous.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    std::shared_ptr<Anchor> anchor;
    uint32_t model_width = 0, model_height = 0;
    bool media_anchor = false;
    if (infer_depth && anchor_worker != nullptr) {
      {
        std::shared_lock lock(anchor_worker->mutex);
        anchor = anchor_worker->completed;
        model_width = anchor_worker->width;
        model_height = anchor_worker->height;
        if (anchor_worker->failed_generation == input.source_generation
            && anchor_worker->failed_sequence <= input.source_sequence) {
          depth_failure_sequence = std::max(depth_failure_sequence, anchor_worker->failed_sequence);
          if (requested_anchor != 0 && anchor_worker->failed_sequence == requested_anchor) {
            anchor_refresh_due = true;
          }
        }
        if (confirmed_media != nullptr && anchor_worker->failed_media == *confirmed_media) {
          depth_failure_sequence = input.source_sequence;
        }
      }
      // A failed refresh can invalidate both the raw anchor and a dense
      // prediction propagated from it. Motion and reader history are separate.
      if (depth_anchor_sequence <= depth_failure_sequence) {
        depth_history_valid = false;
        depth_anchor_sequence = 0;
      }
      if (confirmed_media != nullptr) {
        std::unique_lock lock(anchor_worker->mutex, std::try_to_lock);
        if (lock.owns_lock() && anchor_worker->media_ready != nullptr && anchor_worker->last_media == *confirmed_media) {
          LARGE_INTEGER now;
          QueryPerformanceCounter(&now);
          const MediaImageDx12 target{.width = width, .height = height,
              .left = (cropped ? input.visible_x : 0u), .top = (cropped ? input.visible_y : 0u),
              .visible_width = (cropped ? input.visible_width : width),
              .visible_height = (cropped ? input.visible_height : height), .format = format, .space = input.color_space};
          if (now.QuadPart < anchor_worker->media_retain_until_qpc && target == anchor_worker->media_target) {
            anchor = std::move(anchor_worker->media_ready);
            anchor->generation = input.source_generation;
            anchor->sequence = input.source_sequence;
            media_anchor = true;
          }
        }
      }
      if (verified_media_anchor != nullptr) {
        if (verified_media_anchor->generation != input.source_generation || verified_media_anchor->sequence < anchor_floor
            || verified_media_anchor->sequence <= depth_failure_sequence
            || verified_media_anchor->sequence > input.source_sequence
            || input.source_sequence - verified_media_anchor->sequence >= RING_SIZE
            || (!media_anchor && anchor != nullptr && anchor->generation == input.source_generation
                && anchor->sequence >= verified_media_anchor->sequence)) {
          verified_media_anchor.reset();
        } else if (!media_anchor) {
          anchor = verified_media_anchor;
        }
      }
    }

    std::array<ID3D12Resource*, RING_SIZE> chain{};
    uint32_t chain_count = 0;
    if (anchor != nullptr && anchor->generation == input.source_generation && anchor->sequence >= anchor_floor
        && anchor->sequence > depth_failure_sequence
        && anchor->sequence <= input.source_sequence && input.source_sequence - anchor->sequence < RING_SIZE) {
      for (uint64_t source = input.source_sequence; source > anchor->sequence; --source) {
        if (source == input.source_sequence) {
          chain[chain_count++] = output.motion.texture.Get();
        } else {
          const auto found = std::find_if(receipts.begin(), receipts.end(), [&](const auto& receipt) {
            return receipt.source_generation == input.source_generation && receipt.source_sequence == source && receipt.motion_ready;
          });
          if (found == receipts.end()) {
            anchor.reset();
            break;
          }
          chain[chain_count++] = found->motion;
        }
      }
    } else {
      anchor.reset();
    }
    const bool use_anchor = anchor != nullptr && (!reset || media_anchor);
    output.anchor = anchor;
    const float fit_scale = (model_width != 0 && model_height != 0
                                 ? std::min(static_cast<float>(model_width) / visible_width, static_cast<float>(model_height) / visible_height)
                                 : 1.f);
    const float scale_x = (model_width != 0 ? visible_width * fit_scale / model_width : 1.f);
    const float scale_y = (model_height != 0 ? visible_height * fit_scale / model_height : 1.f);
    Constants constants{depth_width, depth_height, analysis_width, analysis_height, 0, 0, transfer_function, depth_history_valid ? 1u : 0u, model_width, model_height, chain_count, use_anchor ? 1u : 0u, scale_x, scale_y, (1.f - scale_x) * 0.5f, (1.f - scale_y) * 0.5f, {input.motion_view_scale_x, input.motion_view_scale_y, input.motion_view_offset_x, input.motion_view_offset_y}, {input.motion_to_uv_x, input.motion_to_uv_y}, native_motion != nullptr ? 1u : 0u, input.native_depth != nullptr ? 1u : 0u, {input.depth_view_scale_x, input.depth_view_scale_y, input.depth_view_offset_x, input.depth_view_offset_y}, {input.native_depth_inverted ? 1u : 0u, std::bit_cast<uint32_t>(jitter_delta[0]), std::bit_cast<uint32_t>(jitter_delta[1]), 0u}, {visible[0], visible[1], visible[2], visible[3]}};
    const auto fit_model_image = [&](Constants* pass) {
      const uint64_t scene_width = (cropped ? input.visible_width : width);
      const uint64_t scene_height = (cropped ? input.visible_height : height);
      const uint64_t model_x = pass->anchor_width * scene_height;
      const uint64_t model_y = pass->anchor_height * scene_width;
      const uint64_t fitted = std::min(model_x, model_y);
      pass->scale_x = static_cast<float>(fitted) / static_cast<float>(model_x);
      pass->scale_y = static_cast<float>(fitted) / static_cast<float>(model_y);
      pass->offset_x = (1.f - pass->scale_x) * .5f;
      pass->offset_y = (1.f - pass->scale_y) * .5f;
      // Use exact texel centers to retain samples at the inclusive fitted boundary.
      const auto first_x = static_cast<uint32_t>((model_x - fitted + scene_height - 1) / (2 * scene_height));
      const auto first_y = static_cast<uint32_t>((model_y - fitted + scene_width - 1) / (2 * scene_width));
      if (2 * first_x >= pass->anchor_width || 2 * first_y >= pass->anchor_height) return false;
      pass->padding[0] = first_x;
      pass->padding[1] = first_y;
      pass->padding[2] = pass->anchor_width - 1 - first_x;
      pass->padding[3] = pass->anchor_height - 1 - first_y;
      return true;
    };
    auto anchor_constants = constants;
    const bool anchor_mapping = model_width != 0 && model_height != 0 && fit_model_image(&anchor_constants);
    StandaloneEstimateSlot* current_estimate = nullptr;
    AmdFlowWorkspace* active_amd_workspace = nullptr;
    Constants current_depth_constants{};
    const auto bind = [&](uint32_t mode, uint32_t page, ID3D12GraphicsCommandList* commands = nullptr) {
      if (commands == nullptr) {
        commands = input.commands;
      }
      const bool pack_anchor = mode == 12 && page == 2;
      auto pass = constants;
      if (pack_anchor || (mode >= 3 && mode <= 5 && anchor_mapping && !media_anchor && anchor != verified_media_anchor)) {
        pass = anchor_constants;
      } else if (mode == 11 || mode == 12 || mode == 14) {
        pass = current_depth_constants;
      }
      pass.mode = mode;
      pass.warmed = constants.warmed;
      pass.width = (mode == 12 ? width : depth_width);
      pass.height = (mode == 12 ? height : depth_height);
      const bool high_quality = (mode == 1 && active_amd_workspace != nullptr);
      if (high_quality) {
        pass.padding[0] = active_amd_workspace->plan.levels[0].step;
      }
      const auto cpu_start = descriptors->GetCPUDescriptorHandleForHeapStart();
      const auto gpu_start = descriptors->GetGPUDescriptorHandleForHeapStart();
      const auto base = (input.slot * PASSES_PER_SOURCE + page) * DESCRIPTORS_PER_PASS;
      const auto cpu = [&](uint32_t index) { return D3D12_CPU_DESCRIPTOR_HANDLE{cpu_start.ptr + (base + index) * descriptor_size}; };
      const auto gpu = [&](uint32_t index) { return D3D12_GPU_DESCRIPTOR_HANDLE{gpu_start.ptr + (base + index) * descriptor_size}; };
      const auto bind_pipeline = [&](const AmdFlowWorkspace* workspace) {
        ID3D12DescriptorHeap* heaps[]{descriptors.Get()};
        commands->SetDescriptorHeaps(1, heaps);
        commands->SetComputeRootSignature(workspace != nullptr ? workspace->guides_root.Get() : root.Get());
        commands->SetPipelineState(workspace != nullptr ? workspace->guides_pipeline.Get() : pipeline.Get());
        commands->SetComputeRoot32BitConstants(0, 36, &pass, 0);
        commands->SetComputeRootDescriptorTable(1, gpu(0));
        commands->SetComputeRootDescriptorTable(2, gpu(24));
        if (workspace != nullptr) {
          commands->SetComputeRootUnorderedAccessView(3, workspace->guide_work.resource->GetGPUVirtualAddress());
        }
      };
      std::array<ID3D12Resource*, 20> sources{};
      if (mode != 11 && mode != 14) sources[0] = current.texture.Get();
      if (mode == 1 || mode == 6 || mode == 9) {
        sources[1] = previous.texture.Get();
        if (mode == 1) {
          sources[0] = analyzed.texture.Get();
          sources[1] = analyzed_previous.texture.Get();
          sources[18] = current.texture.Get();
          sources[19] = previous.texture.Get();
        }
        sources[2] = (allow_estimation && native_motion == nullptr ? output.vectors.texture.Get() : nullptr);
        sources[3] = (use_amd_motion ? scene_change.texture.Get() : nullptr);
        sources[16] = native_motion;
        sources[17] = input.native_depth;
      }
      if (mode >= 3 && mode <= 5) {
        sources[3] = (use_amd_motion ? scene_change.texture.Get() : nullptr);
        sources[4] = (use_anchor ? anchor->output.resource.Get() : nullptr);
        sources[5] = (depth_history_valid ? outputs[previous_slot].depth.texture.Get() : nullptr);
        for (uint32_t index = 0; index < chain_count && use_anchor; ++index) sources[6 + index] = chain[index];
        sources[14] = output.confidence.texture.Get();
        sources[15] = output.motion.texture.Get();
      }
      if (mode == 11 || mode == 14) {
        sources[4] = current_estimate->output.resource.Get();
      }
      if (mode == 17) {
        sources[5] = output.depth.texture.Get();
      }
      for (uint32_t index = 0; index < sources.size(); ++index) {
        DXGI_FORMAT source_format = DXGI_FORMAT_R16_FLOAT;
        if (index < 2) {
          source_format = (mode == 1 ? DXGI_FORMAT_R16G16B16A16_FLOAT : format);
        }
        if (index == 2) source_format = DXGI_FORMAT_R16G16_SINT;
        if (index == 3) source_format = DXGI_FORMAT_R32_UINT;
        if (index == 16) source_format = (sources[index] != nullptr ? sources[index]->GetDesc().Format : DXGI_FORMAT_R16G16_FLOAT);
        if (index == 17) source_format = (sources[index] != nullptr ? native_depth_view : DXGI_FORMAT_R32_FLOAT);
        if (index >= 18) source_format = format;
        if ((index >= 6 && index < 14) || index == 15) source_format = DXGI_FORMAT_R16G16_FLOAT;
        D3D12_SHADER_RESOURCE_VIEW_DESC view{.Format = source_format,
                                             .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
                                             .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                             .Texture2D = {.MipLevels = 1}};
        if (index == 4) {
          view.Format = DXGI_FORMAT_UNKNOWN;
          view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
          view.Buffer = {.NumElements = (mode == 11 || mode == 14 ? pass.anchor_width * pass.anchor_height
                                         : use_anchor ? model_width * model_height : 1u),
                         .StructureByteStride = sizeof(float)};
        }
        device->CreateShaderResourceView(sources[index], &view, cpu(index));
      }
      if (high_quality) {
        const D3D12_SHADER_RESOURCE_VIEW_DESC seed_view{.Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
            .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D, .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
            .Texture2D = {.MipLevels = 1}};
        device->CreateShaderResourceView(active_amd_workspace->seeds[0][0].texture.Get(), &seed_view, cpu(20));
        auto* contours = active_amd_workspace->budget.resource.Get();
        const D3D12_SHADER_RESOURCE_VIEW_DESC contour_view{.Format = DXGI_FORMAT_R32_TYPELESS,
            .ViewDimension = D3D12_SRV_DIMENSION_BUFFER, .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
            .Buffer = {.NumElements = static_cast<uint32_t>(contours->GetDesc().Width / sizeof(uint32_t)),
                       .Flags = D3D12_BUFFER_SRV_FLAG_RAW}};
        device->CreateShaderResourceView(contours, &contour_view, cpu(21));
      }
      std::array<ID3D12Resource*, 6> destinations{};
      if (mode == 0) destinations[0] = analyzed.texture.Get();
      if (mode == 1 || mode == 6) {
        destinations[1] = output.motion.texture.Get();
        destinations[2] = output.confidence.texture.Get();
      }
      if (mode == 3 || mode == 9 || mode == 13) destinations[4] = output.depth.texture.Get();
      if ((mode >= 3 && mode <= 5) || mode == 14) destinations[5] = output.alignment.resource.Get();
      if (mode == 17) {
        destinations[4] = output.resolved_depth.texture.Get();
        destinations[5] = output.alignment.resource.Get();
      }
      if (mode == 18) destinations[4] = output.resolved_depth.texture.Get();
      if (mode == 11 || mode == 14) {
        destinations[4] = current_estimate->depth.texture.Get();
      } else if (mode == 12) {
        destinations[3] = (pack_anchor ? pending_anchors[input.slot]->input.resource.Get()
                                      : current_estimate->input.resource.Get());
      }
      const std::array<DXGI_FORMAT, 6> formats{DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16_FLOAT,
                                               DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_UNKNOWN};
      for (uint32_t index = 0; index < destinations.size(); ++index) {
        D3D12_UNORDERED_ACCESS_VIEW_DESC view{.Format = formats[index], .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D};
        if (index == 3) {
          view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
          view.Buffer = {.NumElements = (pass.anchor_width != 0 ? pass.anchor_width * pass.anchor_height * 3 : 64u),
                         .StructureByteStride = sizeof(float)};
        }
        if (index == 5) {
          view.Format = DXGI_FORMAT_R32_TYPELESS;
          view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
          view.Buffer = {.NumElements = 64, .Flags = D3D12_BUFFER_UAV_FLAG_RAW};
        }
        device->CreateUnorderedAccessView(destinations[index], nullptr, &view, cpu(24 + index));
      }
      bind_pipeline(high_quality ? active_amd_workspace : nullptr);
    };
    const auto uav_barrier = [&](ID3D12Resource* resource, ID3D12GraphicsCommandList* list = nullptr) {
      const D3D12_RESOURCE_BARRIER barrier{.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .UAV = {.pResource = resource}};
      (list != nullptr ? list : input.commands)->ResourceBarrier(1, &barrier);
    };
    if (use_amd_motion) {
      analyzed.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      bind(0, 0);
      input.commands->Dispatch((analysis_width + 7) / 8, (analysis_height + 7) / 8, 1);
      analyzed.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      analyzed_previous.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      output.vectors.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      scene_change.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      const FfxOpticalflowDispatchDescription dispatch{.commandList = ffxGetCommandListDX12(input.commands),
                                                       .color = ffxGetResourceDX12(analyzed.texture.Get(), ffxGetResourceDescriptionDX12(analyzed.texture.Get()), L"Nexus source analysis", FFX_RESOURCE_STATE_COMPUTE_READ),
                                                       .opticalFlowVector = ffxGetResourceDX12(output.vectors.texture.Get(), ffxGetResourceDescriptionDX12(output.vectors.texture.Get()), L"Nexus AMD flow", FFX_RESOURCE_STATE_UNORDERED_ACCESS),
                                                       .opticalFlowSCD = ffxGetResourceDX12(scene_change.texture.Get(), ffxGetResourceDescriptionDX12(scene_change.texture.Get()), L"Nexus AMD cut", FFX_RESOURCE_STATE_UNORDERED_ACCESS),
                                                       .reset = reset || flow_sequence + 1 != input.source_sequence,
                                                       .backbufferTransferFunction = static_cast<int>(transfer_function),
                                                       .minMaxLuminance = {input.minimum_luminance, input.maximum_luminance}};
      if (ffxOpticalflowContextDispatch(&optical_flow, &dispatch) != FFX_OK) return Result::FAILED;
      if (flow_sequence + 1 != input.source_sequence) flow_sources = 0;
      ++flow_sources;
      flow_sequence = input.source_sequence;
      output.vectors.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      scene_change.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    if (allow_estimation) {
      ++dispatched_sources;
    }
    output.motion.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    output.confidence.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    bool ready = false;
    if (use_nvof) {
      if (!nvof_motion->Record(input, NvofConstants(input, visible), format,
                               output.motion.texture.Get(), output.confidence.texture.Get(), &ready)) return Result::FAILED;
    } else if (native_motion != nullptr || use_amd_motion) {
      ready = (native_motion != nullptr ? native_ready : flow_sources > 6);
      constants.warmed = ready ? 1u : 0u;
      if (amd_requested && ready) {
        const bool resources_ready = AmdFlowResourcesReady(input);
        if (visible != previous_visible || input.color_space != previous_color_space) {
          amd_flow.fallback = AmdFlowFallback::SOURCE_CHANGED;
        } else if (cropped && !SupportsAmdFlowCrop(amd_flow.grid, {width, height}, {input.visible_width, input.visible_height})) {
          amd_flow.fallback = AmdFlowFallback::UNSUPPORTED_GEOMETRY;
        } else {
          const auto plan = (amd_workspace != nullptr ? amd_workspace->plan
                                                     : PlanAmdFlow(amd_flow.grid, {depth_width, depth_height}));
          amd_flow.fallback = plan.fallback;
          if (amd_flow.fallback == AmdFlowFallback::NONE && !asynchronous_receipt && !FitsFixedAmdFlowBudget(plan)) {
            amd_flow.fallback = AmdFlowFallback::WORK_BUDGET;
          }
          if (amd_flow.fallback == AmdFlowFallback::NONE && amd_setup_failure != AmdFlowFallback::NONE) {
            amd_flow.fallback = amd_setup_failure;
          }
          if (amd_flow.fallback == AmdFlowFallback::NONE && !resources_ready) {
            amd_flow.fallback = AmdFlowFallback::RESOURCES_UNAVAILABLE;
          }
          if (amd_flow.fallback == AmdFlowFallback::NONE && amd_workspace == nullptr) {
            if (asynchronous_receipt || amd_preparation != nullptr) {
              if (amd_preparation == nullptr) {
                amd_preparation = AmdFlowPreparation::Start(device.Get(), plan);
              }
              if (amd_preparation == nullptr) {
                amd_setup_failure = AmdFlowFallback::RESOURCES_UNAVAILABLE;
              } else if (amd_preparation->complete.load(std::memory_order_acquire)) {
                amd_setup_failure = amd_preparation->fallback;
                if (amd_setup_failure == AmdFlowFallback::NONE) {
                  amd_workspace = std::move(amd_preparation->workspace);
                }
                amd_preparation.reset();
              } else {
                amd_flow.fallback = AmdFlowFallback::SHADERS_PREPARING;
              }
            } else {
              auto workspace = std::unique_ptr<AmdFlowWorkspace>(new (std::nothrow) AmdFlowWorkspace{});
              amd_setup_failure = AmdFlowFallback::RESOURCES_UNAVAILABLE;
              if (workspace != nullptr) {
                workspace->plan = plan;
                amd_setup_failure = workspace->Initialize(device.Get());
                if (amd_setup_failure == AmdFlowFallback::NONE) amd_workspace = std::move(workspace);
              }
            }
            if (amd_setup_failure == AmdFlowFallback::RESOURCES_UNAVAILABLE) {
              amd_retry_frame = {input.source_generation, input.source_sequence};
            }
            if (amd_setup_failure != AmdFlowFallback::NONE) {
              amd_flow.fallback = amd_setup_failure;
            }
          }
        }
        const bool record_high = amd_flow.fallback == AmdFlowFallback::NONE;
        if (record_high) amd_flow.actual = (asynchronous_receipt ? AmdFlowRefinement::PENDING : AmdFlowRefinement::HIGH);
        if (resources_ready) {
          const auto restart_limit = (record_high && asynchronous_receipt ? amd_workspace->plan.restart_limit : 0u);
          amd_flow.product_id = flow_status.Begin(device.Get(), amd_flow, restart_limit);
          if (amd_flow.product_id == 0) amd_retry_frame = {input.source_generation, input.source_sequence};
        }
        if (record_high && amd_flow.product_id != 0) {
          active_amd_workspace = amd_workspace.get();
          active_amd_workspace->Record(device.Get(), input, descriptor_size, {depth_width, depth_height},
                                       analyzed.texture.Get(), analyzed_previous.texture.Get(), scene_change.texture.Get(),
                                       current.texture.Get(), previous.texture.Get(), visible, native_depth_view, asynchronous_receipt);
        } else if (record_high) {
          // Reserve the completion before recording HQ so the fallback tier
          // remains knowable even if the status allocation fails.
          amd_flow.actual = AmdFlowRefinement::STANDARD;
          amd_flow.fallback = AmdFlowFallback::RESOURCES_UNAVAILABLE;
        }
      }
      bind(native_motion != nullptr ? 6u : 1u, 1);
      if (active_amd_workspace != nullptr && asynchronous_receipt) {
        active_amd_workspace->DispatchPlannedGuides(input.commands, {depth_width, depth_height},
                                                    output.motion.texture.Get(), output.confidence.texture.Get(),
                                                    input.native_depth != nullptr);
      } else {
        input.commands->Dispatch((depth_width + 7) / 8, (depth_height + 7) / 8, 1);
      }
      if (amd_requested) {
        if (amd_flow.product_id != 0) {
          scene_change.Transition(input.commands, D3D12_RESOURCE_STATE_COPY_SOURCE);
          const D3D12_TEXTURE_COPY_LOCATION source{.pResource = scene_change.texture.Get(),
              .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
          const D3D12_TEXTURE_COPY_LOCATION target{.pResource = flow_status.readback.Get(),
              .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
              .PlacedFootprint = {.Footprint = {.Format = DXGI_FORMAT_R32_UINT, .Width = 1, .Height = 1,
                  .Depth = 1, .RowPitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT}}};
          const D3D12_BOX history_bits{1, 0, 0, 2, 1, 1};
          input.commands->CopyTextureRegion(&target, 0, 0, 0, &source, &history_bits);
          scene_change.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
          if (active_amd_workspace != nullptr && asynchronous_receipt) {
            input.commands->CopyBufferRegion(flow_status.readback.Get(), AmdFlowStatusSlot::SEARCH_WORK_OFFSET,
                                             active_amd_workspace->budget.resource.Get(), 0,
                                             AmdFlowStatusSlot::SEARCH_WORK_BYTES);
            active_amd_workspace->CopyGuideWork(input.commands, flow_status.readback.Get());
          }
        } else if (!ready) {
          amd_flow.write_status = AmdFlowWriteStatus::WARMING;
        }
      }
    }
    // Learned depth uses the selected motion provider to reproject its history.
    constants.warmed = ready ? 1u : 0u;
    output.motion.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    output.confidence.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    if ((ready || current_model_depth) && estimate_session != nullptr) {
      if (estimated_slot == nullptr) {
        auto candidate = std::make_unique<StandaloneEstimateSlot>();
        candidate->session = std::move(estimate_session);
        if (candidate->Initialize(device.Get(), depth_width, depth_height)) {
          estimated_slot = std::move(candidate);
        }
      }
      current_estimate = estimated_slot.get();
      if (current_estimate != nullptr) {
        auto& pass = current_depth_constants;
        pass = constants;
        pass.anchor_width = current_estimate->session->width;
        pass.anchor_height = current_estimate->session->height;
        if (!fit_model_image(&pass)) {
          current_estimate = nullptr;
        } else {
          const auto depth_constants = camera::VirtualCamera::DepthConstants();
          std::ranges::copy(depth_constants, pass.depth_view);
        }
      }
      const bool can_record = current_estimate != nullptr && SUCCEEDED(current_estimate->allocator->Reset());
#if defined(NR_NEXUS_DEV_CONTROL)
      if (can_record) {
        current_estimate->timing.Start(device.Get(), current_estimate->session->queue.Get(),
            {.group = 1, .epoch = input.source_generation, .sequence = input.source_sequence,
             .reference_sequence = sequence}, 3);
        if (split_pack) current_estimate->MarkComputeBegin(device.Get(), *depth_prefix);
      }
#endif
      if (can_record && SUCCEEDED(current_estimate->convert->Reset(current_estimate->allocator.Get(), nullptr))) {
        auto* const conversion = current_estimate->convert.Get();
#if defined(NR_NEXUS_DEV_CONTROL)
        const bool time_model = !split_pack || current_estimate->timed_depth_fence != nullptr;
        if (time_model) current_estimate->timing.Mark(conversion, 1);
#endif
        bind(12, 6, source_copy);
        source_copy->Dispatch((current_estimate->session->width + 7) / 8,
                              (current_estimate->session->height + 7) / 8, 1);
        uav_barrier(current_estimate->input.resource.Get(), source_copy);

        D3D12_RESOURCE_BARRIER raw_depth{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
            .Transition = {.pResource = current_estimate->output.resource.Get(), .Subresource = 0,
                           .StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                           .StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE}};
        conversion->ResourceBarrier(1, &raw_depth);
        current_estimate->depth.Transition(conversion, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        bind(current_model_depth ? 14u : 11u, 7, conversion);
        if (current_model_depth) {
          constexpr uint32_t mode = offsetof(Constants, mode) / sizeof(uint32_t);
          conversion->SetComputeRoot32BitConstant(0, 15u, mode);
          conversion->Dispatch(1, 1, 1);
          uav_barrier(output.alignment.resource.Get(), conversion);
          conversion->SetComputeRoot32BitConstant(0, 14u, mode);
        }
        conversion->Dispatch((depth_width + 7) / 8, (depth_height + 7) / 8, 1);
        if (current_model_depth && resolve_depth) {
          uav_barrier(current_estimate->depth.texture.Get(), conversion);
          uav_barrier(output.alignment.resource.Get(), conversion);
          constexpr uint32_t mode = offsetof(Constants, mode) / sizeof(uint32_t);
          conversion->SetComputeRoot32BitConstant(0, 16u, mode);
          conversion->Dispatch((depth_width + 7) / 8, (depth_height + 7) / 8, 1);
        }
        current_estimate->depth.Transition(conversion, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        if (current_model_depth) {
          D3D12_RESOURCE_BARRIER coverage{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
              .Transition = {.pResource = output.alignment.resource.Get(), .Subresource = 0,
                  .StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
          conversion->ResourceBarrier(1, &coverage);
          conversion->CopyBufferRegion(output.feedback.Get(), DEPTH_COVERAGE_OFFSET, output.alignment.resource.Get(),
                                       DEPTH_COVERAGE_OFFSET, sizeof(uint32_t));
          std::swap(coverage.Transition.StateBefore, coverage.Transition.StateAfter);
          conversion->ResourceBarrier(1, &coverage);
        }
        std::swap(raw_depth.Transition.StateBefore, raw_depth.Transition.StateAfter);
        conversion->ResourceBarrier(1, &raw_depth);
#if defined(NR_NEXUS_DEV_CONTROL)
        if (time_model) {
          current_estimate->timing.Mark(conversion, 2);
          current_estimate->timing.Resolve(conversion);
        }
#endif
        if (SUCCEEDED(conversion->Close())) {
          current_estimate->prepared = {input.source_generation, input.source_sequence};
          current_estimate->writes_coverage = current_model_depth;
          current_estimate->reference_sequence = (ready && !reset ? sequence : 0);
          if (split_pack) depth_prefix->packed = true;
        }
      }
    }
    if (infer_depth && !media_anchor && anchor_mapping
        && (anchor_refresh_due || requested_anchor == 0 || input.source_sequence - requested_anchor >= ANCHOR_INTERVAL)) {
      {
        std::unique_lock lock(anchor_worker->mutex);
        if (anchor_worker->initialized && !anchor_worker->busy) {
          // The pool slot is retained through the producer and model fences and all GPU readers.
          const auto available = std::ranges::find_if(anchor_worker->pool,
                                                      [](const auto& slot) { return slot != nullptr && slot.use_count() == 1; });
          if (available != anchor_worker->pool.end()) {
            auto request = *available;
            request->generation = input.source_generation;
            request->sequence = input.source_sequence;
            request->producer_fence.Reset();
            request->producer_value = 0;
            pending_anchors[input.slot] = std::move(request);
            anchor_worker->recording_mask |= (1u << input.slot);
          }
        }
      }
      if (pending_anchors[input.slot] != nullptr) {
        bind(12, 2);
        input.commands->Dispatch((model_width + 7) / 8, (model_height + 7) / 8, 1);
        uav_barrier(pending_anchors[input.slot]->input.resource.Get());
        requested_anchor = input.source_sequence;
        anchor_refresh_due = false;
      }
    }

    if (infer_depth) {
      // Alignment is fit on the GPU from overlapping, visible surfaces and then
      // robustly reweighted. No per-frame image or statistic is read by the CPU.
      // Use the same reduction kernel for the first anchor; with no valid old
      // history its defined result is identity, not an uninitialized UAV.
      bind(4, 3);
      input.commands->Dispatch(1, 1, 1);
      uav_barrier(output.alignment.resource.Get());
      if (use_anchor && depth_history_valid) {
        bind(5, 4);
        input.commands->Dispatch(1, 1, 1);
        uav_barrier(output.alignment.resource.Get());
      }
      output.depth.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      bind(3, 5);
      input.commands->Dispatch((depth_width + 7) / 8, (depth_height + 7) / 8, 1);
      output.depth.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      depth_history_valid = ready && (depth_history_valid || use_anchor);
      if (depth_history_valid && use_anchor) {
        depth_anchor_sequence = anchor->sequence;
      }
      if (output.feedback != nullptr) {
        D3D12_RESOURCE_BARRIER copy_point{.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                                          .Transition = {.pResource = output.alignment.resource.Get(), .Subresource = 0, .StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, .StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE}};
        input.commands->ResourceBarrier(1, &copy_point);
        input.commands->CopyBufferRegion(output.feedback.Get(), 0, output.alignment.resource.Get(), 0,
                                         DEPTH_COVERAGE_OFFSET + sizeof(uint32_t));
        std::swap(copy_point.Transition.StateBefore, copy_point.Transition.StateAfter);
        input.commands->ResourceBarrier(1, &copy_point);
        if (depth_history_valid) {
          output.coverage_depth = (resolve_depth ? output.resolved_depth.texture.Get() : output.depth.texture.Get());
        }
      }
    }
    const bool native_depth_ready = normalize_native_depth && input.native_depth != nullptr;
    const bool use_resolved_depth = resolve_depth && infer_depth && depth_history_valid;
    const bool plane_ready = fixed_depth || (resolve_depth && missing_depth && !use_resolved_depth);
    if (resolve_depth && infer_depth) {
      // Preserve the partially valid producer history while making a whole-domain SDK input.
      output.resolved_depth.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      bind(use_resolved_depth ? 17u : 18u, 8);
      input.commands->Dispatch((depth_width + 7) / 8, (depth_height + 7) / 8, 1);
      output.resolved_depth.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    } else if (plane_ready || native_depth_ready) {
      output.depth.Transition(input.commands, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      bind(plane_ready ? 13u : 9u, 5);
      input.commands->Dispatch((depth_width + 7) / 8, (depth_height + 7) / 8, 1);
      output.depth.Transition(input.commands, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    const bool depth_ready = depth_history_valid || native_depth_ready || plane_ready;
    if (allow_estimation && camera_gather != nullptr) {
      const auto index = input.slot % camera::D3D12Gather::SLOT_COUNT;
      auto& sample = camera_samples[index];
      if (sample.frame.sequence != 0 && camera_gather->Read(index, sample.frame, nullptr) != camera::Readback::PENDING) {
        sample = {};
      }
      using Depth = CameraSampleDepthDx12;
      const CameraSampleFrameDx12 current_camera_input{
          .epoch = input.source_generation, .sequence = input.source_sequence,
          .visible_x = (cropped ? input.visible_x : 0u), .visible_y = (cropped ? input.visible_y : 0u),
          .visible_width = (cropped ? input.visible_width : width), .visible_height = (cropped ? input.visible_height : height),
          .depth = (native_depth_ready ? Depth::NATIVE_DEVICE
                                      : depth_history_valid ? Depth::ESTIMATED_RELATIVE_INVERSE : Depth::UNAVAILABLE),
          .native_depth_inverted = native_depth_ready && input.native_depth_inverted,
          .jitter_known = jitter_known, .motion_is_unjittered = native_motion != nullptr,
          .raster_jitter_u = (jitter_known ? input.native_jitter_u : 0.f),
          .raster_jitter_v = (jitter_known ? input.native_jitter_v : 0.f)};
      const bool same_visible = current_camera_input.visible_x == previous_camera_input.visible_x
          && current_camera_input.visible_y == previous_camera_input.visible_y
          && current_camera_input.visible_width == previous_camera_input.visible_width
          && current_camera_input.visible_height == previous_camera_input.visible_height;
      const bool compatible_jitter = current_camera_input.jitter_known == previous_camera_input.jitter_known;
      if (reset || !same_visible || !compatible_jitter) {
        camera_tracker->Reset();
      }
      if (!reset && same_visible && compatible_jitter && ready && current_camera_input.depth != Depth::UNAVAILABLE
          && previous_slot != input.slot
          && previous_camera_input.depth != Depth::UNAVAILABLE && sample.frame.sequence == 0) {
        const std::array current_jitter{current_camera_input.raster_jitter_u, current_camera_input.raster_jitter_v};
        const std::array previous_jitter_uv{previous_camera_input.raster_jitter_u, previous_camera_input.raster_jitter_v};
        const camera::GatherConstants gather_constants{
            .current_visible = visible, .previous_visible = visible,
            .transfer_function = transfer_function, .previous_transfer_function = previous_camera_transfer,
            .current_depth_is_estimated = current_camera_input.depth == Depth::ESTIMATED_RELATIVE_INVERSE,
            .previous_depth_is_estimated = previous_camera_input.depth == Depth::ESTIMATED_RELATIVE_INVERSE,
            .current_raster_jitter_uv = current_jitter, .previous_raster_jitter_uv = previous_jitter_uv,
            .motion_to_raster_uv = (current_camera_input.motion_is_unjittered
                ? std::array{previous_jitter_uv[0] - current_jitter[0], previous_jitter_uv[1] - current_jitter[1]}
                : std::array{0.f, 0.f})};
        const auto current_frame = camera::SampleFrameId(current_camera_input);
        bool resource_mismatch = false;
        if (camera_gather->Record(index, input.commands,
                {.previous = previous_camera_input, .current = current_camera_input, .constants = gather_constants,
                 .motion = {output.motion.texture.Get()}, .current_depth = {output.depth.texture.Get()},
                 .previous_depth = {outputs[previous_slot].depth.texture.Get()}, .confidence = {output.confidence.texture.Get()},
                 .current_color = {current.texture.Get()}, .previous_color = {source_color[previous_source].texture.Get()}},
                &resource_mismatch)) {
          sample = {.frame = current_frame, .x = current_camera_input.visible_x, .y = current_camera_input.visible_y,
                    .width = current_camera_input.visible_width, .height = current_camera_input.visible_height,
                    .contains_estimated_depth = gather_constants.current_depth_is_estimated != 0
                        || gather_constants.previous_depth_is_estimated != 0};
        } else if (resource_mismatch) {
          camera_resource_mismatch = current_frame;
        }
      }
      previous_camera_input = current_camera_input;
      previous_camera_transfer = transfer_function;
    }
    previous_jitter = (jitter_known ? std::optional(std::array{input.native_jitter_u, input.native_jitter_v}) : std::nullopt);
    generation = input.source_generation;
    sequence = input.source_sequence;
    if (allow_estimation) {
      nvof_was_used = use_nvof;
    }
    previous_native_only = !allow_estimation;
    previous_source = current_source;
    previous_slot = input.slot;
    previous_visible = visible;
    previous_color_space = input.color_space;
    output.motion_source = (native_motion != nullptr ? MotionSourceDx12::NATIVE
        : use_nvof ? MotionSourceDx12::NV_ESTIMATED
        : use_amd_motion ? MotionSourceDx12::AMD_ESTIMATED : MotionSourceDx12::UNAVAILABLE);
    output.amd_flow = amd_flow;
    if (motion_source != nullptr && (ready || (amd_requested && flow_receipt != nullptr))) {
      *motion_source = output.motion_source;
    }
    if (flow_receipt != nullptr) {
      *flow_receipt = output.amd_flow;
    }
    auto* consumer_depth = (resolve_depth && infer_depth ? output.resolved_depth.texture.Get() : output.depth.texture.Get());
    *result = {.result = (ready ? Result::READY : Result::WARMING),
        .motion = (allow_estimation || ready ? output.motion.texture.Get() : nullptr),
        .depth = (allow_estimation || depth_ready ? consumer_depth : nullptr),
        .confidence = (allow_estimation || ready ? output.confidence.texture.Get() : nullptr),
        .source_color = current.texture.Get(), .source_generation = generation, .source_sequence = sequence,
        .dispatched_sources = dispatched_sources, .width = depth_width, .height = depth_height,
        .motion_ready = ready, .depth_ready = depth_ready};
    output.media_anchor = media_anchor && use_anchor;
    // This advisory uses the confirmed Present cadence, never the decoder's order.
    stage_refresh.store(infer_depth && !output.media_anchor
                            && (anchor_refresh_due || requested_anchor == 0
                                || sequence - requested_anchor >= ((depth_support_low ? EARLIEST_ANCHOR_REFRESH : ANCHOR_INTERVAL) - 1)),
                        std::memory_order_relaxed);
    receipts[input.slot] = *result;
#if defined(NR_NEXUS_DEV_CONTROL)
    if (!split_pack && current_estimate != nullptr && current_estimate->prepared == camera::FrameId{generation, sequence}) {
      // This list executes before the model and the conversion resolves its timestamps.
      current_estimate->timing.Mark(input.commands, 0);
    }
#endif
    return result->result;
  }
};

}  // namespace renodx::addons::dlss5::temporal_backend::dx12
