#pragma once
#include "Runtime/RuntimeLaunchSettings.h"
#include "GroundTruthBatch.h"
#include "CameraPath.h"
#include "LightPath.h"

namespace zen::runtime
{
enum class RuntimeExit : int
{
    Success  = 0,
    Setup    = 2,
    Package  = 3,
    Renderer = 4
};

struct RuntimeOptions
{
    std::string                  groundTruth;
    std::string                  output;
    HeapVector<GroundTruthFrame> batch;
    std::string                  cameraPath;
    HeapVector<CameraPathKey>    cameraKeys;
    std::string                  lightPath;
    LightPath                    lightKeys;
    uint64_t                     frames{0};
    uint64_t                     readWorkers{4};
    uint64_t                     giEntryFrame{0};
    uint64_t                     warmupFrames{128}; // Hidden frames before frame 1; see RuntimeWindowSettings.
    uint64_t                     captureStart{0};
    HeapVector<uint64_t>         captureFrames; // Sorted and unique; writes <capture>.frame-N.ppm at only these frames.
    std::string                  capture;
    std::string                  pipelineCache;
    std::string                  profile;
    std::string                  logPath;
    bool                         requireValidation{};
    bool                         fixedStep{false};
    bool                         captureLinear{false};
    bool                         captureLinearRGB{false};
    glm::uvec4                   captureGI{0};
    bool                         startPaused{false};
    bool                         rhiOverride{false};
    bool                         noUI{false};
    bool                         gpuMarkers{false};
    bool                         deviceLossDiagnostics{};
    std::optional<uint64_t>      stallReportSeconds;
    std::optional<uint64_t>      stallFatalSeconds;
    bool                         pipelineStatistics{false};
    bool                         hybridHitStream{false};
    bool                         traceDraws{false};
    bool                         disableRT{false};
    uint64_t                     deviceMemoryLimitMB{0}; // Zero uses the device's own heaps.
    std::string                  geometryPageDirectory;
    uint64_t                     worldRadiusMeters{240};
    uint64_t                     worldPreloadMeters{0};
    uint64_t                     worldPrefetchFrames{0};
    uint64_t                     worldRebaseMeters{1024};
    uint64_t                     worldHysteresisMeters{30};
    uint64_t                     geometryPoolMiB{0};
    std::optional<float>         geometryError;
    bool                         textureStreaming{false};
    uint64_t                     texturePoolMiB{4096};
    uint32_t                     materialMipSkip{0};    // Diagnostic: drop N finest material mip levels on load (0..31).
    bool                         traceResidency{false}; // Diagnostic: write <profile>.residency.jsonl sharing audit.
    bool                         gpuCulling{true};
    bool                         temporalAA{false};
};

RuntimeExit RunApplication(const RuntimeLaunchSettings& setup, const RuntimeOptions& options);
} // namespace zen::runtime
