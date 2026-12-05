TEST_P(RayQueryIntegrationTest, HitLightingUsesActualMaterialsAndRTVisibilityOutsideTheVoxelCache)
{
    if (device->GetGPUInfo().rayQuery.IsUsable())
    {
        ShaderProgramManager::GetInstance().StoreProgram(
            ZEN_NEW() ComputeFileSP(device, "RayHitLightingCheckSP", "VoxelGI/Calibration/ray_hit_lighting_check.comp.spv"));
        if (SupportsHybridRayTracingPipeline(device->GetGPUInfo()))
        {
            const HeapVector<ShaderProgram::StageFile> modules = {
                {RHIShaderStage::eRayGeneration, "VoxelGI/Calibration/ray_hit_lighting_check.rgen.spv"},
                {RHIShaderStage::eMiss, "VoxelGI/ray_radiance.rmiss.spv"},
                {RHIShaderStage::eMiss, "VoxelGI/ray_shadow.rmiss.spv"},
                {RHIShaderStage::eClosestHit, "VoxelGI/hybrid_hit.rchit.spv"},
                {RHIShaderStage::eAnyHit, "VoxelGI/ray_alpha_radiance.rahit.spv"},
                {RHIShaderStage::eAnyHit, "VoxelGI/ray_alpha.rahit.spv"}};
            ShaderProgramManager::GetInstance().StoreProgram(ZEN_NEW()
                                                                 RayTracingFileSP(device, "RayHitPipelineCheckSP", modules));
        }
        sg::Scene source;
        source.GetAABB() = sg::AABB(Vec3(-1), Vec3(3, 1, 1));
        asset::Vertex                   vertices[12]{};
        uint32_t                        indices[12];
        HeapVector<UniquePtr<sg::Node>> nodes;
        sg::SubMesh*                    primitives[4]{};
        // Two receivers, an occluder and a light fixture: an emissive surface above receiver 1
        // around an imported light. Shadow rays pass through the fixture; surface rays hit it.
        const Vec3  colors[]  = {Vec3(1, 0.25f, 0), Vec3(0, 0.5f, 1), Vec3(1), Vec3(1)};
        const Vec3  centers[] = {Vec3(0), Vec3(2, 0, 0), Vec3(0.5f, 0, 0.5f), Vec3(2, 0, 0.75f)};
        const float radii[]   = {0.5f, 0.5f, 0.25f, 0.25f};
        for (uint32_t part = 0; part < 4; ++part)
        {
            const float center = centers[part].x;
            const float radius = radii[part];
            for (uint32_t corner = 0; corner < 3; ++corner)
            {
                const uint32_t index   = part * 3 + corner;
                vertices[index].pos    = Vec4(center
                                                  + (corner == 0   ? -radius
                                                     : corner == 1 ? radius
                                                                   : 0),
                                              corner == 2 ? radius : -radius, centers[part].z, 1);
                vertices[index].normal = Vec4(0, 0, 1, 0);
                vertices[index].color  = Vec4(1);
                indices[index]         = index;
            }
            UniquePtr<sg::Material> material    = MakeUnique<sg::Material>("hit material");
            material->index                     = part;
            material->data.baseColorFactor      = Vec4(colors[part], 1);
            material->data.metallicFactor       = 0;
            material->data.materialProperties.z = 1;
            material->data.emissiveFactor       = Vec4(part == 3 ? Vec3(1) : Vec3(0), 0);
            UniquePtr<sg::Mesh> mesh            = MakeUnique<sg::Mesh>("hit triangle");
            mesh->SetAABB(Vec3(center - radius, -radius, 0), Vec3(center + radius, radius, std::max(0.5f, centers[part].z)));
            UniquePtr<sg::SubMesh> primitive = MakeUnique<sg::SubMesh>("surface", part * 3, 3, 3);
            primitives[part]                 = primitive.Get();
            primitive->SetMaterial(part, material.Get());
            mesh->AddSubMesh(primitive.Get());
            UniquePtr<sg::Node> node = MakeUnique<sg::Node>(part, "surface instance");
            node->SetData(part, Mat4(1));
            node->AddComponent(mesh.Get());
            source.AddRenderableNode(node.Get());
            nodes.push_back(std::move(node));
            source.AddComponent(std::move(primitive));
            source.AddComponent(std::move(mesh));
            source.AddComponent(std::move(material));
        }
        // Only the emissive surface around a light becomes a fixture; the plain occluder keeps blocking.
        for (uint32_t part = 2; part < 4; ++part)
        {
            sg::LightProperties properties;
            properties.position = centers[part];
            source.AddComponent(sg::Light::CreatePointLight("imported light", properties));
        }
        source.SetNodes(std::move(nodes));
        sg::Camera camera(Vec3(0, 0, 0.25f), Vec3(0), 1);
        SceneData  data{};
        data.pScene      = &source;
        data.pVertices   = vertices;
        data.numVertices = 12;
        data.pIndices    = indices;
        data.numIndices  = 12;
        data.pCamera     = &camera;
        asset::PrepareScenePlacement(source, asset::ScenePlacement::PreserveAuthored);
        RenderScene scene(device, data);
        for (uint32_t part = 0; part < 4; ++part)
        {
            EXPECT_TRUE(primitives[part]->castsShadows) << part;
            EXPECT_EQ(scene.SubMeshCastsShadows(part, 0, *primitives[part]), part != 3) << part;
        }
        scene.LoadSceneMaterials();
        scene.PrepareBuffers();
        ASSERT_TRUE(scene.SetVoxelBounds(sg::AABB(Vec3(10), Vec3(11))));
        SceneRayQuery queries(device);

        RHITextureCreateInfo info;
        info.type  = RHITextureType::eCube;
        info.width = info.height = 1;
        info.arrayLayers         = 6;
        info.format              = DataFormat::eR32G32B32A32SFloat;
        info.usageFlags.SetFlags(RHITextureUsageFlagBits::eSampled, RHITextureUsageFlagBits::eTransferDst);
        RHITexture* environment = device->CreateTexture(info);
        textures.push_back(environment);
        const Vec3 sky(0.25f, 0.5f, 0.75f);
        const Vec4 pixels[] = {Vec4(sky, 1), Vec4(sky, 1), Vec4(sky, 1), Vec4(sky, 1), Vec4(sky, 1), Vec4(sky, 1)};
        RHIBuffer* upload =
            Buffer(sizeof(pixels), RHIFlags<RHIBufferUsageFlagBits>(RHIBufferUsageFlagBits::eTransferSrcBuffer), pixels);
        HeapVector<float> zeros(ZEN_ENVIRONMENT_IMPORTANCE_ROWS + 1, 0);
        RHIBuffer*        distribution =
            Buffer(static_cast<uint32_t>(zeros.size() * sizeof(float)),
                   RHIFlags<RHIBufferUsageFlagBits>(RHIBufferUsageFlagBits::eStorageBuffer), zeros.data());
        RHIFlags<RHIBufferUsageFlagBits> outputUsage;
        outputUsage.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eTransferSrcBuffer);
        RHIBuffer* output = Buffer(6 * sizeof(Vec4), outputUsage, nullptr, RHIBufferAllocateType::eGPU);
        RHIBuffer* readback =
            Buffer(6 * sizeof(Vec4), RHIFlags<RHIBufferUsageFlagBits>(RHIBufferUsageFlagBits::eTransferDstBuffer), nullptr,
                   RHIBufferAllocateType::eCPURead);
        RHISampler*      sampler = device->CreateSampler({});
        HeapVector<Vec4> queryResults(12);
        for (uint32_t iteration = 0; iteration < (SupportsHybridRayTracingPipeline(device->GetGPUInfo()) ? 12u : 6u);
             ++iteration)
        {
            SCOPED_TRACE(iteration);
            const uint32_t scenario = iteration % 6;
            const bool     pipeline = iteration >= 6;
            ASSERT_TRUE(scene.SetInstanceEnabled(2, scenario == 1 || scenario == 2 || scenario == 4));
            const Mat4 transform = scenario == 2 ? glm::translate(Mat4(1), Vec3(-0.5f, 0, 0))
                                 : scenario == 4
                                     ? glm::translate(Mat4(1), Vec3(0.5f, 0, 0.5f)) * glm::scale(Mat4(1), Vec3(2048, 2048, 1))
                                           * glm::translate(Mat4(1), Vec3(-0.5f, 0, -0.5f))
                                     : Mat4(1);
            ASSERT_TRUE(scene.SetInstanceTransform(2, transform));
            {
                sg::MaterialData material = source.GetComponents<sg::Material>()[0]->data;
                material.baseColorFactor  = Vec4(scenario == 5 ? Vec3(0, 0, 1) : colors[0], 1);
                ASSERT_TRUE(scene.UpdateMaterial(0, material));
            }
            ASSERT_TRUE(scene.Update());
            RenderGraph& graph = *device->GetCurrentFrameRDG();
            ASSERT_TRUE(graph.Begin());
            ASSERT_TRUE(queries.BuildRenderGraph(scene));
            if (scenario == 0)
            {
                for (uint32_t face = 0; face < 6; ++face)
                {
                    RHIBufferTextureCopyRegion region;
                    region.bufferOffset = face * sizeof(Vec4);
                    region.textureSize  = RHIOffset3D(1);
                    region.textureSubresources.aspect.SetFlag(RHITextureAspectFlagBits::eColor);
                    region.textureSubresources.baseArrayLayer = face;
                    graph.AddTransferPass("UploadHitSky").CopyBufferToTexture(upload, environment, region);
                }
            }
            VoxelGIUniformData gi{};
            gi.gridMinVoxelSize = Vec4(10, 10, 10, 0.01f);
            gi.volume           = Vec4(1, 1, 1, 1);
            gi.limits.z         = 1;
            gi.lighting         = Vec4(scenario < 3 ? 1 : 0, scenario >= 3 ? 1 : 0, 0, 1);
            SceneUniformData lighting{};
            lighting.environment              = Vec4(1, 0, 1, 0);
            lighting.environmentOrientation   = Vec4(0, 0, 0, 1);
            lighting.lightInfo.x              = 1;
            lighting.lights[0].positionRange  = Vec4(1, 0, 1, 0);
            lighting.lights[0].directionType  = Vec4(0, 0, -1, scenario == 2 ? 0 : 1);
            lighting.lights[0].colorIntensity = Vec4(Vec3(1), glm::pi<float>() * (scenario == 2 ? 1 : std::sqrt(8.0f)));
            lighting.lights[0].coneShadow.z   = 1;
            RDGComputePassDesc    compute;
            RDGRayTracingPassDesc rays;
            RDGDispatchPassDesc&  pass =
                pipeline ? static_cast<RDGDispatchPassDesc&>(rays) : static_cast<RDGDispatchPassDesc&>(compute);
            pass.SetShaderProgramName(pipeline ? "RayHitPipelineCheckSP" : "RayHitLightingCheckSP");
            pass.SetQueuePreference(RDGQueuePreference::ePreferAsyncCompute);
            pass.BindValue("uGISettings", gi);
            pass.BindValue("uSceneData", lighting);
            queries.BindInputs(pass, scene);
            for (const char* name : {"EnvironmentRows", "EnvironmentColumns", "EnvironmentLuminance", "EnvironmentTiles",
                                     "EnvironmentSources", "EnvironmentResidualRows", "EnvironmentResidualColumns"})
            {
                pass.BindStorageBuffer(name, distribution);
            }
            pass.BindSampledTexture("coneEnvironmentMap", sampler, environment->GetDefaultView());
            pass.BindStorageBuffer("Results", output, RDGContentGuarantee::eFullWrite);
            if (pipeline)
            {
                rays.SetShaderGroups(
                    {{RHIRayTracingShaderGroupType::eRayGeneration, 0},
                     {RHIRayTracingShaderGroupType::eMiss, 1},
                     {RHIRayTracingShaderGroupType::eMiss, 2},
                     {RHIRayTracingShaderGroupType::eHit, kUnusedRayTracingShader, 3, 4},
                     {RHIRayTracingShaderGroupType::eHit, kUnusedRayTracingShader, kUnusedRayTracingShader, 5}},
                    2);
                graph.AddRayTracingPass(std::move(rays)).RecordPassCommands([](RDGPassCmdEncoder& encoder) {
                    encoder.TraceRays(2, 1, 1);
                });
            }
            else
            {
                graph.AddComputePass(std::move(compute)).RecordPassCommands([](RDGPassCmdEncoder& encoder) {
                    encoder.Dispatch(2, 1, 1);
                });
            }
            graph.AddTransferPass("ReadHitLighting").CopyBuffer(output, readback, {0, 0, 6 * sizeof(Vec4)}).NeverCull();
            ASSERT_TRUE(graph.End()) << graph.GetResult().message;
            const bool succeeded = device->ExecuteRenderGraph(graph);
            queries.OnRenderGraphExecuted(succeeded ? RenderFrameResult::eSubmitted : RenderFrameResult::eFailed);
            ASSERT_TRUE(succeeded);
            device->WaitForIdle();
            const Vec4* values = reinterpret_cast<const Vec4*>(readback->Map());
            ASSERT_NE(values, nullptr);
            for (uint32_t receiver = 0; receiver < 2; ++receiver)
            {
                const Vec3 color    = scenario == 5 && receiver == 0 ? Vec3(0, 0, 1) : colors[receiver];
                const bool blocked  = scenario == 4 || ((scenario == 1 || scenario == 2) && receiver == 0);
                const Vec3 expected = blocked ? Vec3(0) : color * 0.96f * (scenario >= 3 ? sky : Vec3(1));
                for (uint32_t component = 0; component < 3; ++component)
                {
                    EXPECT_NEAR(values[receiver][component], expected[component], 2e-4f);
                    if (pipeline)
                    {
                        EXPECT_FLOAT_EQ(values[receiver][component], queryResults[scenario * 2 + receiver][component]);
                    }
                }
                EXPECT_EQ(values[receiver].w, float(receiver));
                // Visibility rays after a shaded primary must retain their independent payload.
                // Upward visibility from receiver 1 passes through the fixture above it.
                EXPECT_EQ(values[receiver + 2u],
                          Vec4(1, scenario == 4 || (scenario == 2 && receiver == 0) ? 1.0f : 0.0f, 0, 1));
                // A surface query upward still hits that fixture, or the occluder below it.
                const float above = scenario == 4 || (scenario == 2 && receiver == 0) ? 0.5f : receiver == 1 ? 0.75f : -1.0f;
                EXPECT_NEAR(values[receiver + 4u].x, above, 1e-5f);
                if (!pipeline)
                {
                    queryResults[scenario * 2 + receiver] = values[receiver];
                }
            }
            readback->Unmap();
        }
        queries.Destroy();
        scene.Destroy();
    }
    else
    {
        GTEST_SKIP() << "Ray queries unavailable on this device";
    }
}

TEST_P(RayQueryIntegrationTest, LightFixturesStayPerInstanceAndRespectTightBounds)
{
    if (device->GetGPUInfo().rayQuery.IsUsable())
    {
        ShaderProgramManager::GetInstance().StoreProgram(
            ZEN_NEW() ComputeFileSP(device, "RayHitLightingCheckSP", "VoxelGI/Calibration/ray_hit_lighting_check.comp.spv"));
        sg::Scene source;
        source.GetAABB() = sg::AABB(Vec3(-1, -1, -1), Vec3(12, 1, 3));
        // Mesh 0: shared flat emissive triangle (radius 0.25, centered at origin in local space).
        // Mesh 1: 0.5 x 0.5 x 0.5 emissive cube represented by two corner triangles spanning [-0.25, 0.25]^3.
        asset::Vertex vertices[9]{};
        uint32_t      indices[9]{};
        const Vec3    sharedPositions[3] = {Vec3(-0.25f, -0.25f, 0.0f), Vec3(0.25f, -0.25f, 0.0f), Vec3(0.0f, 0.25f, 0.0f)};
        for (uint32_t i = 0; i < 3; ++i)
        {
            vertices[i].pos    = Vec4(sharedPositions[i], 1.0f);
            vertices[i].normal = Vec4(0, 0, 1, 0);
            vertices[i].color  = Vec4(1);
            indices[i]         = i;
        }
        const Vec3 boxPositions[6] = {Vec3(-0.25f, -0.25f, -0.25f), Vec3(0.25f, -0.25f, -0.25f), Vec3(0.25f, 0.25f, -0.25f),
                                      Vec3(-0.25f, -0.25f, 0.25f),  Vec3(0.25f, -0.25f, 0.25f),  Vec3(0.25f, 0.25f, 0.25f)};
        for (uint32_t i = 0; i < 6; ++i)
        {
            vertices[3 + i].pos    = Vec4(boxPositions[i], 1.0f);
            vertices[3 + i].normal = Vec4(0, 0, 1, 0);
            vertices[3 + i].color  = Vec4(1);
            indices[3 + i]         = 3 + i;
        }
        UniquePtr<sg::Material> emissive    = MakeUnique<sg::Material>("emissive bulb");
        emissive->index                     = 0;
        emissive->data.baseColorFactor      = Vec4(1);
        emissive->data.materialProperties.z = 1;
        emissive->data.emissiveFactor       = Vec4(1, 1, 1, 0);
        UniquePtr<sg::Mesh> sharedMesh      = MakeUnique<sg::Mesh>("shared emissive mesh");
        sharedMesh->SetAABB(Vec3(-0.25f, -0.25f, 0.0f), Vec3(0.25f, 0.25f, 0.0f));
        UniquePtr<sg::SubMesh> sharedSubMesh = MakeUnique<sg::SubMesh>("shared bulb", 0, 3, 3);
        sg::SubMesh*           sharedPrim    = sharedSubMesh.Get();
        sharedPrim->SetMaterial(0, emissive.Get());
        sharedMesh->AddSubMesh(sharedPrim);
        UniquePtr<sg::Mesh> boxMesh = MakeUnique<sg::Mesh>("emissive cube");
        boxMesh->SetAABB(Vec3(-0.25f), Vec3(0.25f));
        UniquePtr<sg::SubMesh> boxSubMesh = MakeUnique<sg::SubMesh>("box prim", 3, 6, 6);
        sg::SubMesh*           boxPrim    = boxSubMesh.Get();
        boxPrim->SetMaterial(0, emissive.Get());
        boxMesh->AddSubMesh(boxPrim);

        // Instance 0 (sharedMesh at x=0, z=0.75): no nearby light -> must cast shadows.
        // Instance 1 (sharedMesh at x=2, z=0.75): encloses light 0 -> fixture (no shadows).
        // Instance 2 (boxMesh at x=10, z=1.65): gap 0.40 to light 1 at z=1.0 (<= 0.575 tight bound) -> fixture.
        // Instance 3 (boxMesh at x=10, z=0.05): gap 0.70 to light 1 (<= old 0.866 diag, > 0.575 tight) -> casts shadows.
        // Instance 4 shares instance 1's mesh and fixture classification.
        const Vec3 offsets[5] = {Vec3(0.0f, 0.0f, 0.75f), Vec3(2.0f, 0.0f, 0.75f), Vec3(10.0f, 0.0f, 1.65f),
                                 Vec3(10.0f, 0.0f, 0.05f), Vec3(2.5f, 0.0f, 0.75f)};
        HeapVector<UniquePtr<sg::Node>> nodes;
        for (uint32_t instance = 0; instance < 5; ++instance)
        {
            UniquePtr<sg::Node> node = MakeUnique<sg::Node>(instance, "emissive instance");
            node->SetData(instance, glm::translate(Mat4(1.0f), offsets[instance]));
            node->AddComponent(instance < 2 || instance == 4 ? sharedMesh.Get() : boxMesh.Get());
            source.AddRenderableNode(node.Get());
            nodes.push_back(std::move(node));
        }
        sg::LightProperties bulbLight;
        bulbLight.position        = Vec3(2.0f, 0.0f, 0.75f);
        UniquePtr<sg::Light> bulb = sg::Light::CreatePointLight("bulb light", bulbLight);
        bulb->enclosure           = glm::uvec2(1, 0);
        source.AddComponent(std::move(bulb));
        sg::LightProperties hangingLight;
        hangingLight.position = Vec3(10.0f, 0.0f, 1.0f);
        source.AddComponent(sg::Light::CreatePointLight("hanging light", hangingLight));
        source.AddComponent(std::move(sharedSubMesh));
        source.AddComponent(std::move(sharedMesh));
        source.AddComponent(std::move(boxSubMesh));
        source.AddComponent(std::move(boxMesh));
        source.AddComponent(std::move(emissive));
        source.SetNodes(std::move(nodes));

        sg::Camera camera(Vec3(0, 0, 0.25f), Vec3(0), 1);
        SceneData  data{};
        data.pScene      = &source;
        data.pVertices   = vertices;
        data.numVertices = 9;
        data.pIndices    = indices;
        data.numIndices  = 9;
        data.pCamera     = &camera;
        asset::PrepareScenePlacement(source, asset::ScenePlacement::PreserveAuthored);
        RenderScene scene(device, data);

        // Shared SubMesh flags must remain unmutated; per-instance fixture status must isolate each instance.
        EXPECT_TRUE(sharedPrim->castsShadows);
        EXPECT_TRUE(boxPrim->castsShadows);
        EXPECT_TRUE(scene.SubMeshCastsShadows(0, 0, *sharedPrim));
        EXPECT_FALSE(scene.SubMeshCastsShadows(1, 0, *sharedPrim));
        EXPECT_FALSE(scene.SubMeshCastsShadows(2, 0, *boxPrim));
        EXPECT_TRUE(scene.SubMeshCastsShadows(3, 0, *boxPrim));
        const HeapVector<SceneMeshDraw> draws = SnapshotSceneDraws(scene, GI_ALL, true, false);
        ASSERT_EQ(draws.size(), 5u);
        EXPECT_FALSE(draws[4].castsShadows);
        EXPECT_NE(scene.GetRayMeshVariant(1), scene.GetRayMeshVariant(0));
        EXPECT_EQ(scene.GetRayMeshVariant(1), scene.GetRayMeshVariant(4));
        scene.SetGIEnclosures({}, false);
        EXPECT_NE(scene.GetRayMeshVariant(1), scene.GetRayMeshVariant(4));
        scene.SetGIEnclosures({}, true);
        EXPECT_EQ(scene.GetRayMeshVariant(1), scene.GetRayMeshVariant(4));
        EXPECT_TRUE(draws[0].castsShadows);
        EXPECT_FALSE(draws[1].castsShadows);
        EXPECT_FALSE(draws[2].castsShadows);
        EXPECT_TRUE(draws[3].castsShadows);

        // Verify hardware TLAS masks: upward shadow ray blocks on instance 0, passes through instance 1,
        // while upward surface rays still hit both shared-mesh instances at z = 0.75.
        scene.LoadSceneMaterials();
        scene.PrepareBuffers();
        ASSERT_TRUE(scene.SetVoxelBounds(sg::AABB(Vec3(20), Vec3(21))));
        SceneRayQuery        queries(device);
        RHITextureCreateInfo info;
        info.type  = RHITextureType::eCube;
        info.width = info.height = 1;
        info.arrayLayers         = 6;
        info.format              = DataFormat::eR32G32B32A32SFloat;
        info.usageFlags.SetFlags(RHITextureUsageFlagBits::eSampled, RHITextureUsageFlagBits::eTransferDst);
        RHITexture* environment = device->CreateTexture(info);
        textures.push_back(environment);
        const Vec4 pixels[6] = {Vec4(1), Vec4(1), Vec4(1), Vec4(1), Vec4(1), Vec4(1)};
        RHIBuffer* upload =
            Buffer(sizeof(pixels), RHIFlags<RHIBufferUsageFlagBits>(RHIBufferUsageFlagBits::eTransferSrcBuffer), pixels);
        HeapVector<float> zeros(ZEN_ENVIRONMENT_IMPORTANCE_ROWS + 1, 0);
        RHIBuffer*        distribution =
            Buffer(static_cast<uint32_t>(zeros.size() * sizeof(float)),
                   RHIFlags<RHIBufferUsageFlagBits>(RHIBufferUsageFlagBits::eStorageBuffer), zeros.data());
        RHIFlags<RHIBufferUsageFlagBits> outputUsage;
        outputUsage.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eTransferSrcBuffer);
        RHIBuffer* output = Buffer(6 * sizeof(Vec4), outputUsage, nullptr, RHIBufferAllocateType::eGPU);
        RHIBuffer* readback =
            Buffer(6 * sizeof(Vec4), RHIFlags<RHIBufferUsageFlagBits>(RHIBufferUsageFlagBits::eTransferDstBuffer), nullptr,
                   RHIBufferAllocateType::eCPURead);
        RHISampler* sampler = device->CreateSampler({});

        ASSERT_TRUE(scene.Update());
        RenderGraph& graph = *device->GetCurrentFrameRDG();
        ASSERT_TRUE(graph.Begin());
        ASSERT_TRUE(queries.BuildRenderGraph(scene));
        EXPECT_EQ(queries.GetBuildStatistics().built, 4u); // Two meshes, each with a caster and a fixture selection.
        for (uint32_t face = 0; face < 6; ++face)
        {
            RHIBufferTextureCopyRegion region;
            region.bufferOffset = face * sizeof(Vec4);
            region.textureSize  = RHIOffset3D(1);
            region.textureSubresources.aspect.SetFlag(RHITextureAspectFlagBits::eColor);
            region.textureSubresources.baseArrayLayer = face;
            graph.AddTransferPass("UploadFixtureTestEnv").CopyBufferToTexture(upload, environment, region);
        }
        VoxelGIUniformData gi{};
        gi.gridMinVoxelSize = Vec4(20, 20, 20, 0.01f);
        gi.volume           = Vec4(1, 1, 1, 1);
        gi.limits.z         = 1;
        gi.lighting         = Vec4(0, 1, 0, 1);
        SceneUniformData lighting{};
        lighting.environment            = Vec4(1, 0, 1, 0);
        lighting.environmentOrientation = Vec4(0, 0, 0, 1);
        RDGComputePassDesc pass;
        pass.SetShaderProgramName("RayHitLightingCheckSP");
        pass.SetPassTag("LightFixturePerInstanceCheck");
        pass.BindValue("uGISettings", gi);
        pass.BindValue("uSceneData", lighting);
        queries.BindInputs(pass, scene);
        for (const char* name : {"EnvironmentRows", "EnvironmentColumns", "EnvironmentLuminance", "EnvironmentTiles",
                                 "EnvironmentSources", "EnvironmentResidualRows", "EnvironmentResidualColumns"})
        {
            pass.BindStorageBuffer(name, distribution);
        }
        pass.BindSampledTexture("coneEnvironmentMap", sampler, environment->GetDefaultView());
        pass.BindStorageBuffer("Results", output, RDGContentGuarantee::eFullWrite);
        graph.AddComputePass(std::move(pass)).RecordPassCommands([](RDGPassCmdEncoder& encoder) { encoder.Dispatch(2, 1, 1); });
        graph.AddTransferPass("ReadFixtureCheck").CopyBuffer(output, readback, {0, 0, 6 * sizeof(Vec4)}).NeverCull();
        ASSERT_TRUE(graph.End()) << graph.GetResult().message;
        const bool succeeded = device->ExecuteRenderGraph(graph);
        queries.OnRenderGraphExecuted(succeeded ? RenderFrameResult::eSubmitted : RenderFrameResult::eFailed);
        ASSERT_TRUE(succeeded);
        device->WaitForIdle();
        const Vec4* values = reinterpret_cast<const Vec4*>(readback->Map());
        ASSERT_NE(values, nullptr);
        EXPECT_FLOAT_EQ(values[2].y, 1.0f); // Instance 0 (shared mesh, no light): blocks shadow ray.
        EXPECT_FLOAT_EQ(values[3].y, 0.0f); // Instance 1 (shared mesh, encloses light): shadow ray passes through.
        EXPECT_NEAR(values[4].x, 0.75f, 1e-5f);
        EXPECT_NEAR(values[5].x, 0.75f, 1e-5f);
        readback->Unmap();
        queries.Destroy();
        scene.Destroy();
    }
    else
    {
        GTEST_SKIP() << "Ray queries unavailable on this device";
    }
}
