/* Copyright (C) 2026. SPDX-License-Identifier: MIT */
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>

#include <cstdint>
#include <vector>

#include <FidelityFX/host/backends/dx11/ffx_dx11.h>
#include <FidelityFX/host/ffx_fsr3.h>

// The public DX11 SDK uses the dynamic CRT. Keep its allocations in this
// one-shot test DLL, and let the application call its actual SDK exports.
static_assert(FFX_SDK_VERSION_MAJOR == 1 && FFX_SDK_VERSION_MINOR == 0 && FFX_SDK_VERSION_PATCH == 1);
static_assert(FFX_FSR3_VERSION_MAJOR == 3 && FFX_FSR3_VERSION_MINOR == 1 && FFX_FSR3_VERSION_PATCH == 2);
static_assert(FFX_FSR3_QUALITY_MODE_PERFORMANCE == 3);
static_assert(sizeof(FfxFsr3ContextDescription) == 504 && sizeof(FfxFsr3DispatchUpscaleDescription) == 1320);

extern "C" __declspec(dllexport) int NexusPrepareFsr3Dx11(
    ID3D11DeviceContext* immediate, ID3D11Texture2D* color, ID3D11Texture2D* motion,
    ID3D11Texture2D* depth, ID3D11Texture2D* output, void** context, const void** request) {
  static FfxFsr3Context effect{};
  static FfxFsr3DispatchUpscaleDescription frame{};
  static std::vector<uint8_t> scratch(ffxGetScratchMemorySizeDX11(1));
  Microsoft::WRL::ComPtr<ID3D11Device> device;
  immediate->GetDevice(&device);
  FfxFsr3ContextDescription info{};
  auto result = ffxGetInterfaceDX11(&info.backendInterfaceUpscaling, ffxGetDeviceDX11(device.Get()),
                                    scratch.data(), scratch.size(), 1);
  if (result != FFX_OK) return result;
  const auto resource = [](ID3D11Texture2D* texture, FfxResourceStates state = FFX_RESOURCE_STATE_COMPUTE_READ) {
    return FfxResource{.resource = texture, .description = GetFfxResourceDescriptionDX11(texture), .state = state};
  };
  frame.commandList = ffxGetCommandListDX11(immediate);
  frame.color = resource(color);
  frame.motionVectors = resource(motion);
  frame.depth = resource(depth);
  frame.upscaleOutput = resource(output, FFX_RESOURCE_STATE_UNORDERED_ACCESS);
  frame.renderSize = {frame.color.description.width, frame.color.description.height};
  frame.upscaleSize = {frame.upscaleOutput.description.width, frame.upscaleOutput.description.height};
  frame.jitterOffset = {.25f, -.25f};
  frame.motionVectorScale = {1.f, 1.f};
  frame.frameTimeDelta = 1000.f / 60.f;
  frame.preExposure = 1.f;
  frame.cameraNear = .1f;
  frame.cameraFar = 100.f;
  frame.cameraFovAngleVertical = 1.f;
  frame.viewSpaceToMetersFactor = 1.f;
  frame.reset = true;
  info.flags = FFX_FSR3_ENABLE_UPSCALING_ONLY | FFX_FSR3_ENABLE_AUTO_EXPOSURE | FFX_FSR3_ENABLE_HIGH_DYNAMIC_RANGE;
  info.maxRenderSize = frame.renderSize;
  info.maxUpscaleSize = info.displaySize = frame.upscaleSize;
  info.backBufferFormat = frame.upscaleOutput.description.format;
  result = ffxFsr3ContextCreate(&effect, &info);
  if (result != FFX_OK) return result;
  *context = &effect;
  *request = &frame;
  return FFX_OK;
}
