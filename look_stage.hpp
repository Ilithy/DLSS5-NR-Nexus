/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

// NR look stage (PLAN_NR_LOOK_V71.md): reshapes the network's EDIT
// e = log2(n / p) at NR resolution and writes N' = n * 2^(t * (e' - e)),
// which every resolve then consumes unchanged, so one set of controls covers
// the SDR, scRGB and PQ codecs alike.
//
// DLSSNR is a Neural Rendering enhancer; nothing here denoises.
//
// This header is the stage's API boundary: the root signature, the constants
// the shaders read (shaders/look_common.hlsli), the per-frame constants
// derived from the settings, and the dispatch recording.  Resources, their
// states and the descriptor heap belong to the caller (dlssnr.hpp's
// workset), so test/dlss5_gpu drives exactly this code against the same
// shaders.

#pragma once

#include <d3d12.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

#include "look_accumulation.hpp"

namespace renodx::addons::dlss5::look {

// Constants.Flags bits; equal to look_common.hlsli.
constexpr uint32_t kFlagBands = 1u << 0;
constexpr uint32_t kFlagTemporal = 1u << 1;
constexpr uint32_t kFlagMotion = 1u << 2;
constexpr uint32_t kFlagAccumulationPlus = 1u << 3;
constexpr uint32_t kFlagTransport = 1u << 4;
constexpr uint32_t kFlagRefLinear = 1u << 5;
constexpr uint32_t kFlagHistoryValid = 1u << 6;
constexpr uint32_t kFlagActualMask = 1u << 7;
constexpr uint32_t kFlagEstimatedConfidence = 1u << 8;
constexpr uint32_t kFlagTransportOnly = 1u << 9;
constexpr uint32_t kFlagSpatialNeutral = 1u << 10;

// Root parameters.
enum : uint32_t {
  kRootSrvSet = 0,      // t0..t3: a codec per-pass set or the pass's look set
  kRootUavTable = 1,    // u0..u8: kUav* below
  kRootConstants = 2,   // b0: Constants
  kRootHistoryIn = 3,   // u10: root UAV
  kRootHistoryOut = 4,  // u9: root UAV
  kRootMotion = 5,      // t4: one motion-vector view
  kRootGuideConfidence = 6,  // t6: matching confidence for this estimated source
  kRootActualMask = 7,      // t7: the mask bound to this layer
  kRootReuseValidity = 8,  // u12: valid pixels for the current original-selection path
  kRootParameterCount,
  kRootAnchorDepth = kRootParameterCount,  // t5: source depth
  kRootAnchor,                            // u11: raw anchor buffer
  kRootAnchorConstants,                   // b1: guide raster and jitter
  kRootAnchorParameterCount,
};

// The UAV table, relative to its base.
enum : uint32_t {
  kUavOutput = 0,       // N' at NR res (RGBA16F), alpha = G_low with transport
  kUavBandA = 1,        // half NR res, RGBA32F
  kUavBandB = 2,        // half NR res, RGBA32F
  kUavBandMaxA = 3,     // half NR res, R32G32F: dilated max, negated min
  kUavBandMaxB = 4,     // half NR res, R32G32F (the dilation ping-pong)
  kUavUpProxy = 5,      // output res, RGBA16F
  kUavUpNeural = 6,     // output res, RGBA16F
  kUavTraceHistogram = 7,  // raw buffer, kTraceWords uints
  kUavTraceBlocks = 8,  // one RGBA32F texel per 32x32 NR block
  kUavCount = 9,
};

constexpr uint32_t kTraceBins = 128;
// 128 bins of a over [-4, 4) at 1/16 stop, then the pixel count, |a| > 1,
// halo pixels (more than 2 stops below the block's brightest input and
// darkened over 0.1 stop), and the min-polarity twin of that halo word
// (darkened over 0.1 stop, more than 2 stops ABOVE the block's darkest
// input; look_trace.cs_5_1.hlsl).
constexpr uint32_t kTraceWords = kTraceBins + 4;
constexpr float kTraceLow = -4.f;
constexpr float kTraceStep = 1.f / 16.f;
constexpr uint32_t kTraceBlock = 32;
// cbuffer LookConstants, dword for dword.
struct Constants {
  uint32_t size[2];
  uint32_t nr_size[2];
  uint32_t full_size[2];
  uint32_t flags;
  uint32_t mode;
  float strength;
  float brighten;
  float darken;
  float max_brighten;
  float max_darken;
  float colour;
  float hue;
  float max_colour;
  float shadows;
  float midtones;
  float highlights;
  float tone;
  float detail;
  float halo;
  uint32_t radius;
  float alpha;          // Compose history weight, based on accepted observations
  float motion_scale[2];
  uint32_t motion_base[2];
  uint32_t motion_grid[2];
  float gf_eps;
  float halo_bright;   // v8: the bright-side twin, 0 = off
  uint32_t min_radius;  // the dilated-min witness radius, half-res px
  uint32_t mid_radius;  // the wide transport radius, half-res px
  uint32_t padding;
};
static_assert(
    sizeof(Constants) == 35 * sizeof(uint32_t),
    "the look root signature declares exactly 35 32-bit constants");

// The player's look values.  Every default is the identity.
// Physical output range for the chain-exit variant. Its unused HaloBright
// word carries this type without changing the per-pass shader ABI.
enum class ChainOutputRange : uint32_t { FLOAT16, UNORM, UFLOAT, FLOAT32 };

struct Settings {
  float strength = 1.f;
  float brighten = 1.f;
  float darken = 1.f;
  float max_brighten = 0.f;  // stops; 0 = off
  float max_darken = 0.f;
  float colour = 1.f;
  float hue = 1.f;
  float max_colour = 0.f;
  float shadows = 1.f;
  float midtones = 1.f;
  float highlights = 1.f;
  float tone = 1.f;
  float detail = 1.f;
  float halo = 0.f;
  // The bright-side twin (v8, NRLookHaloBrightSide): suppresses the soft
  // dark skirt NR can leave on the BRIGHTER side of dark objects, where the
  // max-polarity guard never opens.  0 = off, the image bit-identical.
  float halo_bright = 0.f;
  float detail_radius = 1.f;  // percent of the NR height
  AccumulationMode accumulation = AccumulationMode::OFF;
  float accumulation_ms = kAccumulationDefaultMs;
  uint32_t upsample = 0;      // kUpsample* below
};

// Upsampling (NRLookUpsample), how NR's edit reaches the output when NR's
// grid is smaller.  Auto (0; Classic through v8.0.1) and Edge-aware (1) take
// the edge-aware transport on every pipeline, with v7's point-sampled SDR
// input.  v8.0.2 silently replaced that input with an area mean, changing
// the image fed to NR even for an explicitly saved 1; that input is now its
// own choice (3).  v8.5.0-rc1 also sent Auto on SDR back to Classic, which
// returned the flat 2x2 blocks v8.0.2 removed (T-BLOCK: 99.8 % of NR cells
// on KCD2's shape, SDR 8-bit at Present below the output); rc2 restores the
// transport.  Classic remains 2.  HDR's v6 codec always area-filters.
constexpr uint32_t kUpsampleAuto = 0;
constexpr uint32_t kUpsampleEdgeAware = 1;
constexpr uint32_t kUpsampleClassic = 2;
constexpr uint32_t kUpsampleAreaInput = 3;

// Every per-pixel gain is the identity: the compose would return N.
inline bool GainsNeutral(const Settings& s) {
  return s.strength == 1.f && s.brighten == 1.f && s.darken == 1.f
      && s.max_brighten <= 0.f && s.max_darken <= 0.f && s.colour == 1.f
      && s.hue == 1.f && s.max_colour <= 0.f && s.shadows == 1.f
      && s.midtones == 1.f && s.highlights == 1.f && s.tone == 1.f
      && s.detail == 1.f && s.halo <= 0.f && s.halo_bright <= 0.f;
}

// Bands are only needed by the current-frame spatial operators.
inline bool BandsWanted(const Settings& s) {
  return s.tone != 1.f || s.detail != 1.f || s.halo > 0.f || s.halo_bright > 0.f;
}

// Edge-aware transport only exists where NR runs below the output: at 1:1
// nothing is dispatched and the resolve reads N bit for bit.  Every mode but
// Classic takes it, on every hook point and codec.  The fallback when its
// programs or surfaces cannot be had is Classic (LookSurfacesWanted,
// RunLookStage).  A grid larger than the output on either axis
// (ComputeNrWorkingResolution never makes one) stays Classic too:
// look_upsample's group tile assumes at most one NR pixel per output pixel.
inline bool TransportWanted(
    const Settings& s, uint32_t nr_width, uint32_t nr_height,
    uint32_t full_width, uint32_t full_height) {
  return s.upsample != kUpsampleClassic && nr_width <= full_width
      && nr_height <= full_height
      && (nr_width != full_width || nr_height != full_height);
}

// Neutral means NOT dispatched: with every gain the identity and no temporal
// or transport work the resolve reads N itself, bit for bit (gate 3b).
inline bool Dispatched(const Settings& s, bool transport) {
  return !GainsNeutral(s) || s.accumulation != AccumulationMode::OFF || transport;
}

// Per-frame inputs the settings cannot know.
struct Frame {
  uint32_t nr_width = 0;
  uint32_t nr_height = 0;
  uint32_t full_width = 0;
  uint32_t full_height = 0;
  bool reference_linear = false;  // HDR worksets reference linear surfaces
  bool transport = false;
  bool estimated_confidence = false;
};

// Temporal behavior reference: Magpie experimental e2c7dee6dd11173ebaa05617328a3425cc1ce4f1.
// The signed per-pass NR edit, resource layout, motion mapping and delivery
// are implemented here against Nexus's own model and color contracts.
struct AccumulationDispatch {
  AccumulationMode mode = AccumulationMode::OFF;
  uint32_t read_version = 0;
  uint32_t write_version = 0;
  float weight = 0.f;
  float reference_white = 1.f;
  bool sampled_mask = false;
  bool transport_only = false;
  float motion_scale[2] = {};
  uint32_t motion_base[2] = {};
  uint32_t motion_grid[2] = {1u, 1u};
  float motion_sample_bias[2] = {};
  float motion_displacement_bias[2] = {};
};

inline uint32_t BandRadius(const Settings& s, uint32_t nr_height) {
  const float half_pixels = s.detail_radius * 0.01f * static_cast<float>(nr_height) * 0.5f;
  return std::clamp(static_cast<uint32_t>(std::lround(half_pixels)), 1u, 64u);
}

inline Constants MakeConstants(const Settings& s, const Frame& f) {
  Constants c{};
  c.size[0] = f.nr_width;
  c.size[1] = f.nr_height;
  c.nr_size[0] = f.nr_width;
  c.nr_size[1] = f.nr_height;
  c.full_size[0] = f.full_width;
  c.full_size[1] = f.full_height;
  c.flags = (BandsWanted(s) ? kFlagBands : 0u)
      | (GainsNeutral(s) ? kFlagSpatialNeutral : 0u)
      | (f.transport ? kFlagTransport : 0u)
      | (f.reference_linear ? kFlagRefLinear : 0u)
      | (f.estimated_confidence ? kFlagEstimatedConfidence : 0u);
  c.strength = s.strength;
  c.brighten = s.brighten;
  c.darken = s.darken;
  c.max_brighten = s.max_brighten;
  c.max_darken = s.max_darken;
  c.colour = s.colour;
  c.hue = s.hue;
  c.max_colour = s.max_colour;
  c.shadows = s.shadows;
  c.midtones = s.midtones;
  c.highlights = s.highlights;
  c.tone = s.tone;
  c.detail = s.detail;
  c.halo = s.halo;
  c.halo_bright = s.halo_bright;
  c.radius = BandRadius(s, f.nr_height);
  // The twin's radii (v8, measured at Detail radius 1 % -> R = 5): the
  // dilated-min witness at 4x (rw = 20 measured equal to rw = 30, while
  // rw = R reaches only ~12 NR px) and the wide transport at 6x (load
  // bearing: r2 = 20 gives 77/59/40 % at lam 4/8/16, r2 = 30 gives
  // 81/69/52).  Clamped because the dilation loop is O(4R) per axis.
  c.min_radius = std::min(c.radius * 4u, 48u);
  c.mid_radius = std::min(c.radius * 6u, 64u);
  c.gf_eps = 0.01f;
  return c;
}

// The existing push/root block is shared with the band, transport and trace
// kernels. Compose has its own grid (nr_size) and doesn't use band radii or
// regularization, so these words carry motion offsets and history ownership.
inline Constants MakeComposeConstants(Constants c, AccumulationDispatch a = {}) {
  c.size[0] = std::bit_cast<uint32_t>(a.motion_sample_bias[0]);
  c.size[1] = std::bit_cast<uint32_t>(a.motion_sample_bias[1]);
  c.mode = std::bit_cast<uint32_t>(a.motion_displacement_bias[0]);
  c.padding = std::bit_cast<uint32_t>(a.motion_displacement_bias[1]);
  c.radius = a.write_version;
  c.min_radius = a.read_version;
  c.alpha = a.weight;
  c.gf_eps = a.reference_white;
  for (uint32_t axis = 0; axis < 2; ++axis) {
    c.motion_scale[axis] = a.motion_scale[axis];
    c.motion_base[axis] = a.motion_base[axis];
    c.motion_grid[axis] = a.motion_grid[axis];
  }
  if (a.mode != AccumulationMode::OFF && a.write_version != 0u) {
    c.flags |= kFlagTemporal | kFlagMotion;
    if (a.read_version != 0u) c.flags |= kFlagHistoryValid;
    if (a.mode == AccumulationMode::OPTICAL_FLOW_PLUS) c.flags |= kFlagAccumulationPlus;
    if (a.sampled_mask) c.flags |= kFlagActualMask;
    if (a.transport_only) c.flags |= kFlagTransportOnly;
  }
  return c;
}

// Chain exit consumes a completed edit, so these per-layer grading controls
// are free. A relative source reads the current frame's scale from t1.
inline void SetChainHdrBrightness(Constants& c, float strength, float white, float divisor) {
  c.max_darken = strength;
  c.colour = white;
  c.hue = divisor;
}

// Builds and serializes the look root signature.  `serialize` is the
// caller's D3D12SerializeRootSignature (the addon resolves it at runtime).
inline HRESULT SerializeRootSignature(
    PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize,
    ID3DBlob** blob,
    ID3DBlob** errors,
    bool capture_anchor = false) {
  D3D12_DESCRIPTOR_RANGE ranges[6]{};
  ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
  ranges[0].NumDescriptors = 4;
  ranges[0].BaseShaderRegister = 0;
  ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
  ranges[1].NumDescriptors = kUavCount;
  ranges[1].BaseShaderRegister = 0;
  ranges[2].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
  ranges[2].NumDescriptors = 1;
  ranges[2].BaseShaderRegister = 4;
  D3D12_ROOT_PARAMETER parameters[kRootAnchorParameterCount]{};
  parameters[kRootSrvSet].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  parameters[kRootSrvSet].DescriptorTable.NumDescriptorRanges = 1;
  parameters[kRootSrvSet].DescriptorTable.pDescriptorRanges = &ranges[0];
  parameters[kRootUavTable].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  parameters[kRootUavTable].DescriptorTable.NumDescriptorRanges = 1;
  parameters[kRootUavTable].DescriptorTable.pDescriptorRanges = &ranges[1];
  parameters[kRootConstants].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  parameters[kRootConstants].Constants.Num32BitValues = sizeof(Constants) / 4;
  parameters[kRootConstants].Constants.ShaderRegister = 0;
  parameters[kRootHistoryIn].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
  parameters[kRootHistoryIn].Descriptor.ShaderRegister = 10;
  parameters[kRootHistoryOut].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
  parameters[kRootHistoryOut].Descriptor.ShaderRegister = 9;
  parameters[kRootMotion].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  parameters[kRootMotion].DescriptorTable.NumDescriptorRanges = 1;
  parameters[kRootMotion].DescriptorTable.pDescriptorRanges = &ranges[2];
  ranges[3] = {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 1, .BaseShaderRegister = 6};
  parameters[kRootGuideConfidence].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  parameters[kRootGuideConfidence].DescriptorTable = {1, &ranges[3]};
  ranges[5] = {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 1, .BaseShaderRegister = 7};
  parameters[kRootActualMask].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  parameters[kRootActualMask].DescriptorTable = {1, &ranges[5]};
  parameters[kRootReuseValidity].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
  parameters[kRootReuseValidity].Descriptor.ShaderRegister = 12;
  if (capture_anchor) {
    ranges[4] = {.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV, .NumDescriptors = 1, .BaseShaderRegister = 5};
    parameters[kRootAnchorDepth].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[kRootAnchorDepth].DescriptorTable = {1, &ranges[4]};
    parameters[kRootAnchor].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[kRootAnchor].Descriptor.ShaderRegister = 11;
    parameters[kRootAnchorConstants].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[kRootAnchorConstants].Constants = {1, 0, 4};
  }
  D3D12_ROOT_SIGNATURE_DESC desc{};
  desc.NumParameters = (capture_anchor ? kRootAnchorParameterCount : kRootParameterCount);
  desc.pParameters = parameters;
  return serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1, blob, errors);
}

struct Pipeline {
  ID3D12RootSignature* root_signature = nullptr;
  ID3D12PipelineState* compose = nullptr;
  ID3D12PipelineState* chain_exit = nullptr;
  ID3D12PipelineState* band = nullptr;
  ID3D12PipelineState* upsample = nullptr;
  ID3D12PipelineState* trace = nullptr;
  ID3D12RootSignature* anchor_root_signature = nullptr;
  ID3D12PipelineState* compose_anchor = nullptr;
  bool compose_anchor_attempted = false;
};

struct AnchorCapture {
  struct Constants {
    uint32_t guide_size[2];
    float guide_offset[2];
  };
  static_assert(sizeof(Constants) == 4 * sizeof(uint32_t));

  D3D12_GPU_DESCRIPTOR_HANDLE depth{};
  D3D12_GPU_VIRTUAL_ADDRESS anchor = 0;
  Constants constants{};
};

// Everything one pass's look dispatches bind.  Every table and root
// descriptor must be valid even where a program's path does not read it
// (the shaders declare the full layout): the caller points unused history at
// any buffer in UAV state and unused motion at any SRV.
struct Bindings {
  ID3D12DescriptorHeap* heap = nullptr;
  D3D12_GPU_DESCRIPTOR_HANDLE codec_set{};  // [ref, P, N, ref|norm]
  D3D12_GPU_DESCRIPTOR_HANDLE look_set{};   // [ref, P, N', ref|norm]
  D3D12_GPU_DESCRIPTOR_HANDLE uav_table{};  // kUav* region
  D3D12_GPU_DESCRIPTOR_HANDLE motion{};
  D3D12_GPU_VIRTUAL_ADDRESS history_in = 0;
  D3D12_GPU_VIRTUAL_ADDRESS history_out = 0;
  D3D12_GPU_DESCRIPTOR_HANDLE estimated_confidence{};
  D3D12_GPU_DESCRIPTOR_HANDLE actual_mask{};
  D3D12_GPU_VIRTUAL_ADDRESS reuse_validity = 0;
};

inline void Bind(
    ID3D12GraphicsCommandList* list, const Pipeline& pipeline,
    ID3D12PipelineState* program, const Bindings& bindings,
    D3D12_GPU_DESCRIPTOR_HANDLE srv_set, const Constants& constants,
    const AnchorCapture* capture = nullptr) {
  ID3D12DescriptorHeap* heaps[] = {bindings.heap};
  list->SetDescriptorHeaps(1, heaps);
  list->SetComputeRootSignature(capture != nullptr ? pipeline.anchor_root_signature : pipeline.root_signature);
  list->SetPipelineState(program);
  list->SetComputeRootDescriptorTable(kRootSrvSet, srv_set);
  list->SetComputeRootDescriptorTable(kRootUavTable, bindings.uav_table);
  list->SetComputeRoot32BitConstants(
      kRootConstants, sizeof(Constants) / 4, &constants, 0);
  list->SetComputeRootUnorderedAccessView(kRootHistoryIn, bindings.history_in);
  list->SetComputeRootUnorderedAccessView(kRootHistoryOut, bindings.history_out);
  list->SetComputeRootDescriptorTable(kRootMotion, bindings.motion);
  list->SetComputeRootDescriptorTable(kRootGuideConfidence,
      bindings.estimated_confidence.ptr != 0 ? bindings.estimated_confidence : bindings.codec_set);
  list->SetComputeRootDescriptorTable(kRootActualMask,
      bindings.actual_mask.ptr != 0 ? bindings.actual_mask : bindings.codec_set);
  list->SetComputeRootUnorderedAccessView(kRootReuseValidity,
      bindings.reuse_validity != 0 ? bindings.reuse_validity : bindings.history_in);
  if (capture != nullptr) {
    list->SetComputeRootDescriptorTable(kRootAnchorDepth, capture->depth);
    list->SetComputeRootUnorderedAccessView(kRootAnchor, capture->anchor);
    list->SetComputeRoot32BitConstants(kRootAnchorConstants, sizeof(capture->constants) / 4, &capture->constants, 0);
  }
}

// Every look pass reads what the previous one wrote through UAVs only, so a
// global UAV barrier orders them without naming each surface.
inline void UavBarrierAll(ID3D12GraphicsCommandList* list) {
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
  list->ResourceBarrier(1, &barrier);
}

// Group D (and E, which filters the bands, or the whole edit without them):
// the five band passes at half NR resolution, then the compose, which leaves
// N' in kUavOutput (UAV state; the caller transitions it for the resolve).
inline void RecordCompose(
    ID3D12GraphicsCommandList* list, const Pipeline& pipeline,
    const Bindings& bindings, Constants constants, const AnchorCapture* capture = nullptr,
    AccumulationDispatch accumulation = {}) {
  if ((constants.flags & kFlagBands) != 0u) {
    Constants band = constants;
    band.size[0] = (constants.nr_size[0] + 1) / 2;
    band.size[1] = (constants.nr_size[1] + 1) / 2;
    for (uint32_t mode = 0; mode < 5; ++mode) {
      band.mode = mode;
      Bind(list, pipeline, pipeline.band, bindings, bindings.codec_set, band);
      list->Dispatch((band.size[0] + 7) / 8, (band.size[1] + 7) / 8, 1);
      UavBarrierAll(list);
    }
  }
  const Constants compose = MakeComposeConstants(constants, accumulation);
  Bind(list, pipeline, capture != nullptr ? pipeline.compose_anchor : pipeline.compose,
       bindings, bindings.codec_set, compose, capture);
  list->Dispatch((constants.nr_size[0] + 15) / 16, (constants.nr_size[1] + 15) / 16, 1);
  UavBarrierAll(list);
}

// Group F: P_up and N'_up at the output resolution, read through the look
// set (N' must be in a shader-resource state by now).
inline void RecordUpsample(
    ID3D12GraphicsCommandList* list, const Pipeline& pipeline,
    const Bindings& bindings, Constants constants) {
  constants.mode = 0;
  constants.size[0] = constants.full_size[0];
  constants.size[1] = constants.full_size[1];
  Bind(list, pipeline, pipeline.upsample, bindings, bindings.look_set, constants);
  list->Dispatch((constants.size[0] + 15) / 16, (constants.size[1] + 15) / 16, 1);
  UavBarrierAll(list);
}

// Group I: clear, then reduce the raw edit into the histogram and the block
// statistics (observe-only; runs with the look off too).
inline void RecordTrace(
    ID3D12GraphicsCommandList* list, const Pipeline& pipeline,
    const Bindings& bindings, Constants constants) {
  constants.size[0] = constants.nr_size[0];
  constants.size[1] = constants.nr_size[1];
  constants.mode = 0;
  Bind(list, pipeline, pipeline.trace, bindings, bindings.codec_set, constants);
  list->Dispatch(1, 1, 1);
  UavBarrierAll(list);
  constants.mode = 1;
  list->SetComputeRoot32BitConstants(
      kRootConstants, sizeof(Constants) / 4, &constants, 0);
  list->Dispatch(
      (constants.nr_size[0] + kTraceBlock - 1) / kTraceBlock,
      (constants.nr_size[1] + kTraceBlock - 1) / kTraceBlock, 1);
  UavBarrierAll(list);
}

}  // namespace renodx::addons::dlss5::look
