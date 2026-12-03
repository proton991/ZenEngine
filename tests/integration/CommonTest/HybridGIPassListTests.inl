constexpr uint32_t kMaxPassListNodes = 512;

bool CompareNodeIds(const RDGNodeMetrics& first, const RDGNodeMetrics& second)
{
    return first.id < second.id;
}

// A recorded pass can still be bypassed by its consumer. Count the outputs read through graph versions.
uint32_t CountPassOutputReads(RenderDevice& device, NameID producerName, NameID consumerName)
{
    RDG_ID producer, consumer;
    for (const RDGNodeMetrics& node : device.GetRDGMetrics().GetLastSnapshot().nodes)
    {
        if (node.name == producerName)
        {
            producer = node.id;
        }
        if (node.name == consumerName)
        {
            consumer = node.id;
        }
    }
    uint32_t outputReads = 0;
    for (const RDGDependency& edge : device.GetCurrentFrameRDG()->GetDependencies())
    {
        outputReads += uint32_t(edge.source == producer && edge.destination == consumer
                                && edge.reason == RDGDependencyReason::eVersionProducer);
    }
    return outputReads;
}

// Live scene-graph passes of one rendered frame in recording order, without uploads and readbacks, as
// one comma-separated list, from the RDG metrics snapshot. `queues` names each pass's planned queue for
// diagnostics and documentation.
std::string CaptureLiveScenePasses(RenderDevice&     device,
                                   RendererServer&   server,
                                   const RenderView& view,
                                   bool&             submitted,
                                   std::string&      queues)
{
    std::string passes;
    submitted                           = server.DispatchRenderWorkloads(view) == RenderFrameResult::eSubmitted;
    const RDGMetricsSnapshot&  snapshot = device.GetRDGMetrics().GetLastSnapshot();
    HeapVector<RDGNodeMetrics> nodes;
    for (const RDGNodeMetrics& node : snapshot.nodes)
    {
        if (node.type != RDGNodeType::eTransferPass)
        {
            nodes.push_back(node);
        }
    }
    // Execution order depends on the submission mode; node identities follow recording order.
    std::sort(nodes.begin(), nodes.end(), CompareNodeIds);
    submitted = submitted && snapshot.sceneDispatch && snapshot.nodes.size() < kMaxPassListNodes;
    queues.clear();
    for (const RDGNodeMetrics& node : nodes)
    {
        passes += (passes.empty() ? "" : ", ") + node.name.ToString();
        queues += node.name.ToString() + "@" + RHIQueueName(node.plannedQueue) + " ";
    }
    return passes;
}

// The target frame flow of each GI tier (RenderPipelineHardeningPlan.md, "Final frame flow"): ReLAX
// denoising at half GI resolution; HW RT with RT pipelines and ReSTIR; Compute with the settled field.
// Steady-state live passes are pinned in recording order, so a new, removed or reordered pass changes
// this list and that table deliberately.
TEST_P(RayQueryIntegrationTest, HybridGIFramePassListsArePinned)
{
    if (SupportsHybridRayTracingPipeline(device->GetGPUInfo()) && device->GetGPUInfo().rayQuery.IsUsable())
    {
        ShaderProgramManager::GetInstance().BuildShaderPrograms(device);
        device->InitializeRendererServer();
        RendererServer&          server = *device->GetRendererServer();
        ForwardBlendSceneFixture fixture(*device);
        ASSERT_TRUE(fixture.Init(1, false, 2, true));
        ASSERT_TRUE(fixture.scene->SetVoxelBounds(sg::AABB(Vec3(-2, -2, -5), Vec3(2, 2, 0))));
        ASSERT_TRUE(fixture.scene->SetEnvironmentLighting(.5f, 0, true, false));
        // Exercise glossy tracing and filtering on real receivers in both native backends;
        // an all-rough fixture only dispatches threads that skip that work.
        sg::MaterialData glossy = fixture.scene->GetMaterialsData()[1];
        glossy.roughnessFactor  = .18f;
        ASSERT_TRUE(fixture.scene->UpdateMaterial(1, glossy));
        SceneLight light;
        light.type            = SceneLightType::eDirectional;
        light.direction       = Vec3(0, 0, -1);
        light.intensity       = 1;
        light.castsShadows    = true;
        const LightId lightId = fixture.scene->GetLights().Add(light);
        ASSERT_NE(lightId, 0u);
        constexpr uint32_t side = 96;
        rc::TextureFormat  format;
        format.width = format.height = side;
        format.depth                 = 1;
        format.format                = DataFormat::eR8G8B8A8UNORM;
        RHITexture* color            = device->CreateTextureColorRT(format, {}, "PassListColor");
        format.format                = DataFormat::eD32SFloat;
        RHITexture* depth            = device->CreateTextureDepthStencilRT(format, {}, "PassListDepth");
        textures.push_back(color);
        textures.push_back(depth);
        ASSERT_NE(color, nullptr);
        ASSERT_NE(depth, nullptr);
        const RenderView  view{color, depth, side, side};
        RDGMetricsOptions metrics;
        metrics.logging.enabled     = true;
        metrics.logging.sampleEvery = 1;
        metrics.logging.minInterval = std::chrono::milliseconds(0);
        metrics.maxNodeDetails      = kMaxPassListNodes;
        device->GetRDGMetrics().Configure(metrics);

        // Steady state of a static scene: shadow maps, the field, voxelization and the radiance cache are
        // current, so only per-frame work is live. HW: ray-traced GI, environment guide, ReSTIR, ReLAX and
        // receiver visibility before deferred lighting. Compute: field trace and ReLAX; map shadows are cached.
        const std::string hardwarePasses =
            "SkyboxDraw, GBufferFrustumCull, OffScreen, LightOccluders, HybridDownsample, "
            "HybridGuidePrepare, HybridTrace, HybridGuideFinish, ReSTIRTemporal, ReSTIRSpatialDiffuse0, "
            "ReSTIRSpatialReflection0, ReSTIRSpatialDiffuse1, ReSTIRSpatialReflection1, GIDenoisePreblur, "
            "GIDenoiseTemporal, GIDenoiseHistoryFix, "
            "GIDenoiseAtrous0, GIDenoiseAtrous1, GIDenoiseAtrous2, HybridReconstruct, "
            "GIDenoiseStabilize, ReceiverVisibilityCoarse, ReceiverVisibility, ForwardBackground, SceneLighting, "
            "ForwardOpaqueDisplay, ForwardHiZ, ForwardCull, ForwardPrefix, ForwardCullScan, ForwardEmit, "
            "ForwardTranslucent, ForwardToneMap";
        const std::string computePasses = "SkyboxDraw, GBufferFrustumCull, OffScreen, HybridDownsample, HybridTrace, "
                                          "GIDenoisePreblur, GIDenoiseTemporal, GIDenoiseHistoryFix, GIDenoiseAtrous0, "
                                          "GIDenoiseAtrous1, GIDenoiseAtrous2, HybridReconstruct, GIDenoiseStabilize, "
                                          "ForwardBackground, SceneLighting, ForwardOpaqueDisplay, ForwardHiZ, ForwardCull, "
                                          "ForwardPrefix, ForwardCullScan, ForwardEmit, ForwardTranslucent, ForwardToneMap";

        const std::string nativeGIPasses =
            "WorldCacheResolve, ScreenProbePlacement, ScreenProbeAdaptive, ScreenProbeProposal, "
            "ScreenProbeTrace, ScreenProbeTemporal, ScreenProbeSpatialHorizontal, ScreenProbeSpatial, ScreenProbeSpread, "
            "ScreenProbePrefilter, "
            "ScreenProbeSpecularSpatial, GlossyTrace, GlossyTemporal, GlossyClamp, GlossyHistoryFix, GlossySpatial, "
            "ScreenProbeGather, "
            "ScreenProbeHistory, GlossyUncovered, ";
        std::string fillHardware = "WorldCacheLighting, WorldCacheStart, ", fillField = fillHardware;
        for (uint32_t bounce = 0; bounce < 4; ++bounce)
        {
            fillHardware += "WorldCacheTraceHits, WorldCacheShade, ";
            fillField    += "WorldCacheShade, ";
        }
        std::string nativePasses = "SkyboxDraw, GBufferFrustumCull, OffScreen, LightOccluders, " + fillHardware + nativeGIPasses
                                 + hardwarePasses.substr(hardwarePasses.find("ReceiverVisibilityCoarse"));
        // The hardware probe trace samples, traces and shades its recorded samples in separate passes; the
        // temporal integration accumulates them.
        nativePasses.replace(nativePasses.find("ScreenProbeTrace, "), std::string_view("ScreenProbeTrace, ").size(),
                             "ScreenProbeSampleHits, ScreenProbeTraceHits, ScreenProbeShadeHits, ");
        // Hardware probes leave the environment's source tiles to per-pixel shadow rays.
        const std::string nativeWithoutSky = nativePasses;
        nativePasses.insert(nativePasses.find("ScreenProbePrefilter"),
                            "ScreenProbeSourceSetup, ScreenProbeSourcesCoarse, ScreenProbeSources, ");
        // The pixel history then keeps the residual sky, and a pass adds the sources back.
        nativePasses.insert(nativePasses.find("GlossyUncovered"), "ScreenProbeSkySources, ");
        const std::string nativeComputePasses = "SkyboxDraw, GBufferFrustumCull, OffScreen, " + fillField + nativeGIPasses
                                              + computePasses.substr(computePasses.find("ForwardBackground"));
        // The Lumen probe layout (LumenProbeModePlan.md): placement, the radiance cache's update (inserted below), 64
        // rays per probe through the shared hit passes, the composite, three filter passes, SH3 irradiance, the
        // per-pixel sources and glossy reflections, the gather, then the half-resolution short-range AO and the pixel
        // history that accumulates and applies it.
        const std::string lumenHead =
            "SkyboxDraw, GBufferFrustumCull, OffScreen, LightOccluders, " + fillHardware
            + "WorldCacheResolve, LumenProbePlacement, LumenProbeAdaptiveMark, LumenProbeAdaptiveSpawn, "
              "LumenProbeGenerateRays, LumenProbeTraceHits, LumenProbeShadeHits, LumenProbeComposite, LumenProbeFilter0, "
              "LumenProbeFilter1, LumenProbeFilter2, LumenProbeIrradiance, ScreenProbeSourceSetup, "
              "ScreenProbeSourcesCoarse, ScreenProbeSources, ";
        const std::string lumenTail = hardwarePasses.substr(hardwarePasses.find("ReceiverVisibilityCoarse"));
        const std::string lumenPasses =
            lumenHead
            + "GlossyTrace, GlossyTemporal, GlossyClamp, GlossyHistoryFix, GlossySpatial, LumenProbeGather, LumenProbeAO, "
              "LumenProbeHistory, GlossyUncovered, "
            + lumenTail;
        // Diffuse only, without temporal accumulation: no glossy reflections, and without a pixel history no AO.
        const std::string lumenDiffusePasses = lumenHead + "LumenProbeGather, " + lumenTail;
        const bool        budgetAvailable    = device->GetGPUMemoryStats().budgetAvailable;
        for (uint32_t tier = 0; tier < 15; ++tier)
        {
            // A movable light is an ordinary light for GI; the seed record adds the new-probe prior pass.
            const bool gather          = tier == 12;
            const bool lumen           = tier >= 13;
            const bool seeded          = tier == 10;
            const bool probeCacheGuide = tier == 11;
            if (seeded)
            {
                light.movable = true;
                ASSERT_TRUE(fixture.scene->GetLights().Update(lightId, light));
            }
            const bool  noSky           = tier == 8;
            const bool  temporal        = tier != 9 && tier != 14;
            const bool  hardware        = tier < 3 || tier >= 7;
            const bool  native          = tier == 1 || tier == 2 || tier == 4 || tier == 5 || (tier >= 8 && !gather);
            const bool  pixelWorldCache = tier == 6 || tier == 7 || gather;
            const bool  diffuseOnly     = tier == 1 || tier == 5 || tier == 14;
            const char* gatherPass      = lumen ? "LumenProbeGather" : "ScreenProbeGather";
            const char* historyPass     = lumen ? "LumenProbeHistory" : "ScreenProbeHistory";
            SCOPED_TRACE(tier);
            SCOPED_TRACE(hardware ? "HW RT tier" : "Compute tier");
            VoxelGIRuntimeSettings settings = server.GetVoxelGISettings();
            if (lumen)
            {
                // Leave the previous tier's pixel gather for screen probes, which restores the controls it set aside.
                SetGIMethod(settings.cone, GIMethod::ScreenProbes);
            }
            settings.resolution       = 64;
            settings.cone.rayProvider = hardware ? VoxelGISettings::RayProvider::Hardware : VoxelGISettings::RayProvider::Voxel;
            settings.cone.rayTracingPipeline = hardware;
            settings.cone.worldRadianceCache = native || pixelWorldCache;
            settings.cone.screenProbeGI      = native;
            settings.cone.probeMode =
                lumen ? VoxelGISettings::ScreenProbeMode::Lumen : VoxelGISettings::ScreenProbeMode::Anchored;
            settings.cone.temporal       = temporal;
            settings.cone.worldCacheSeed = seeded;
            settings.cone.probeRadianceCache =
                probeCacheGuide ? VoxelGISettings::ProbeRadianceCache::Guide : VoxelGISettings::ProbeRadianceCache::Off;
            settings.cone.specularOcclusion      = !diffuseOnly;
            settings.cone.environmentLighting    = !noSky;
            settings.cone.restirGI               = hardware;
            settings.cone.pixelResolutionDivisor = 2;
            // Ray-traced shadows with reuse, as the optimal configuration: a coarse grid, then refinement.
            SetGIShadows(settings.cone, GIShadows::RayTracedReuse);
            if (gather)
            {
                SetGIMethod(settings.cone, GIMethod::PixelGather);
            }
            server.RequestDeferredLightingRenderer()->SetDeterministicGuideCapture(false);
            ASSERT_TRUE(server.ApplyVoxelGISettings(settings));
            server.SetRenderOption(RenderOption::eVoxelGI);
            // Warm up until GI renders from a settled field, then require two identical steady frames.
            bool settled             = false;
            bool probeCacheScheduled = false;
            for (uint32_t frame = 0; frame < 256 && !settled; ++frame)
            {
                ASSERT_EQ(server.DispatchRenderWorkloads(view), RenderFrameResult::eSubmitted);
                if (probeCacheGuide)
                {
                    uint32_t initializations = 0;
                    bool     scheduled       = false;
                    for (const RDGNodeMetrics& node : device->GetRDGMetrics().GetLastSnapshot().nodes)
                    {
                        initializations += uint32_t(node.name == "ProbeCacheInitialize");
                        scheduled       |= node.name == "ProbeCacheClear";
                    }
                    EXPECT_EQ(initializations, uint32_t(scheduled && !probeCacheScheduled));
                    probeCacheScheduled |= scheduled;
                }
                device->WaitForPreviousFrames();
                device->NextFrame();
                settled = frame >= 8 && server.GetRenderingStatus().effective == RenderAlgorithm::eVoxelGI
                       && !server.IsPreparingGI() && !server.IsRefiningGI();
            }
            ASSERT_TRUE(settled);
            EXPECT_EQ(probeCacheScheduled, probeCacheGuide && budgetAvailable);
            EXPECT_EQ(server.RequestVoxelGI()->UsesHardwareQueries(), hardware);
            EXPECT_EQ(server.RequestVoxelGI()->UsesRayTracingPipeline(), hardware);
            EXPECT_EQ(server.RequestVoxelGI()->UsesFieldTraversal(), !hardware);
            bool              submitted = false;
            std::string       queues;
            const std::string first = CaptureLiveScenePasses(*device, server, view, submitted, queues);
            ASSERT_TRUE(submitted);
            if (pixelWorldCache)
            {
                EXPECT_EQ(CountPassOutputReads(*device, "WorldCacheResolve", "HybridTrace") != 0, budgetAvailable);
                server.RequestDeferredLightingRenderer()->SetDeterministicGuideCapture(true);
            }
            device->WaitForPreviousFrames();
            device->NextFrame();
            const std::string second = CaptureLiveScenePasses(*device, server, view, submitted, queues);
            ASSERT_TRUE(submitted);
            if (pixelWorldCache)
            {
                EXPECT_EQ(CountPassOutputReads(*device, "WorldCacheResolve", "HybridTrace") != 0, budgetAvailable);
            }
            if (probeCacheGuide && budgetAvailable)
            {
                // The CDF consumes this frame's integrated directional atlas.
                EXPECT_GE(CountPassOutputReads(*device, "ProbeCacheIntegrate", "ScreenProbeProposal"), 1u);
            }
            if (lumen && budgetAvailable)
            {
                // The Lumen lighting PDF and the probe rays beyond their handoff read this frame's updated cache.
                EXPECT_GE(CountPassOutputReads(*device, "ProbeCacheIntegrate", "LumenProbeGenerateRays"), 1u);
                EXPECT_GE(CountPassOutputReads(*device, "ProbeCacheIntegrate", "LumenProbeTraceHits"), 1u);
            }
            if (native && budgetAvailable)
            {
                if (lumen && temporal)
                {
                    // The Lumen history reads the gathered sky, bounce and specular and this frame's AO, and gives
                    // scene lighting the final sky and bounce, with the AO and the sky's sources applied.
                    EXPECT_EQ(CountPassOutputReads(*device, gatherPass, historyPass), 3u);
                    EXPECT_EQ(CountPassOutputReads(*device, "LumenProbeAO", historyPass), 1u);
                    EXPECT_EQ(CountPassOutputReads(*device, historyPass, "SceneLighting"), 2u);
                }
                else if (temporal)
                {
                    // Both diffuse signals must go through history before scene lighting samples them. With
                    // per-pixel sources, the sky reaches scene lighting after the pass that adds them back.
                    const uint32_t composed = hardware && !noSky ? 1u : 0u;
                    EXPECT_EQ(CountPassOutputReads(*device, "ScreenProbeGather", "ScreenProbeHistory"), 2u);
                    EXPECT_EQ(CountPassOutputReads(*device, "ScreenProbeHistory", "SceneLighting"), 2u - composed);
                    EXPECT_EQ(CountPassOutputReads(*device, "ScreenProbeHistory", "ScreenProbeSkySources"), composed);
                    EXPECT_EQ(CountPassOutputReads(*device, "ScreenProbeSkySources", "SceneLighting"), composed);
                }
                else
                {
                    EXPECT_GE(CountPassOutputReads(*device, gatherPass, "SceneLighting"), 2u);
                }
            }
            device->WaitForPreviousFrames();
            device->NextFrame();
            RecordProperty(hardware ? "hardware_queues" : "compute_queues", queues);
            EXPECT_EQ(first, second);
            const HybridGIRenderer* hybrid = server.RequestDeferredLightingRenderer()->GetHybridGI();
            if (native && !budgetAvailable)
            {
                EXPECT_EQ(hybrid->GetWorldCacheCapacity(), 0u);
                EXPECT_EQ(hybrid->GetScreenProbeCount(), 0u);
                EXPECT_EQ(hybrid->GetGIExtent(), glm::uvec2(side));
                EXPECT_NE(second.find("HybridTrace"), std::string::npos);
                EXPECT_EQ(second.find(gatherPass), std::string::npos);
                EXPECT_EQ(second.find(historyPass), std::string::npos);
                continue;
            }
            std::string expected = lumen    ? (diffuseOnly ? lumenDiffusePasses : lumenPasses)
                                 : noSky    ? nativeWithoutSky
                                 : native   ? (hardware ? nativePasses : nativeComputePasses)
                                 : hardware ? hardwarePasses
                                            : computePasses;
            if (pixelWorldCache)
            {
                if (budgetAvailable)
                {
                    expected.insert(expected.find(hardware ? "HybridGuidePrepare" : "HybridTrace"),
                                    (hardware ? fillHardware : fillField) + "WorldCacheResolve, ");
                }
                EXPECT_EQ(hybrid->GetWorldCacheCapacity() != 0u, budgetAvailable);
                EXPECT_EQ(hybrid->GetScreenProbeCount(), 0u);
            }
            if (gather && budgetAvailable)
            {
                expected.insert(expected.find("GIDenoiseAtrous0"), "GIDenoiseAntiFirefly, ");
                expected.erase(expected.find("GIDenoiseAtrous2, "), std::string_view("GIDenoiseAtrous2, ").size());
                // The traced reflection sky leaves the material's environment term as a signed difference.
                expected.insert(expected.find("ReceiverVisibilityCoarse"), "HybridSpecularDifference, ");
                EXPECT_EQ(hybrid->GetGIExtent(), glm::uvec2(side / 2u));
            }
            // The anchored guide tier opts into the probe radiance cache; the Lumen layout always updates it before its
            // ray generation, as Lumen does.
            if (probeCacheGuide || lumen)
            {
                const uint32_t slots = hybrid->GetProbeRadianceCache().Capacity();
                ASSERT_NE(slots, 0u);
                std::string update =
                    "ProbeCacheClear, ProbeCacheMark, ProbeCacheRemap, ProbeCacheRequests, ProbeCachePartition, "
                    "ProbeCacheAllocate, ProbeCacheBudget, ProbeCacheSchedule, ";
                for (uint32_t chunk = 0u; chunk < ZEN_PROBE_CACHE_CHUNKS(slots); ++chunk)
                {
                    update += "ProbeCacheTrace, ProbeCacheShade, ProbeCacheIntegrate, ";
                }
                expected.insert(expected.find(lumen ? "LumenProbeGenerateRays" : "ScreenProbeProposal"), update);
            }
            if (seeded)
            {
                expected.insert(expected.find("ScreenProbeSpatialHorizontal"), "ScreenProbePrior, ");
            }
            // The Lumen lists above are complete.
            if (!temporal && !lumen)
            {
                expected.erase(expected.find("ScreenProbeHistory, "), std::string_view("ScreenProbeHistory, ").size());
                expected.erase(expected.find("GlossyClamp, "), std::string_view("GlossyClamp, ").size());
                if (expected.find("ScreenProbeSkySources, ") != std::string::npos)
                {
                    expected.erase(expected.find("ScreenProbeSkySources, "),
                                   std::string_view("ScreenProbeSkySources, ").size());
                }
            }
            if (diffuseOnly && !lumen)
            {
                const size_t firstSpecular = expected.find("ScreenProbePrefilter");
                expected.erase(firstSpecular, expected.find("ScreenProbeGather") - firstSpecular);
                expected.erase(expected.find("GlossyUncovered, "), std::string_view("GlossyUncovered, ").size());
            }
            EXPECT_EQ(second, expected) << queues;
            if (native)
            {
                EXPECT_EQ(hybrid->GetGIExtent(), glm::uvec2(side));
                // Lumen: 6 x 6 uniform 16-pixel probes and room for half as many adaptive ones.
                EXPECT_EQ(hybrid->GetScreenProbeCount(), lumen ? 54u : diffuseOnly ? 288u : 216u);
                EXPECT_NE(hybrid->GetWorldCacheCapacity(), 0u);
            }
        }
    }
}
