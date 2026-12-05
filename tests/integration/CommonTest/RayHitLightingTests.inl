TEST_P(RayQueryIntegrationTest, HitLightingUsesActualMaterialsAndRTVisibilityOutsideTheVoxelCache)
{
    if (device->GetGPUInfo().rayQuery.IsUsable())
    {
        ShaderProgramManager::GetInstance().BuildShaderPrograms(device);
        device->InitializeRendererServer();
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
        ShaderProgramManager::GetInstance().BuildShaderPrograms(device);
        device->InitializeRendererServer();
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
        UniquePtr<sg::Material> emissive          = MakeUnique<sg::Material>("emissive bulb");
        emissive->index                           = 0;
        emissive->data.baseColorFactor            = Vec4(1);
        emissive->data.materialProperties.z       = 1;
        emissive->data.emissiveFactor             = Vec4(1, 1, 1, 0);
        UniquePtr<sg::Material> glassShade        = MakeUnique<sg::Material>("transmissive lamp shade");
        glassShade->index                         = 1;
        glassShade->data.baseColorFactor          = Vec4(1);
        glassShade->data.materialProperties.z     = 1;
        glassShade->data.sheenColorTransmission.w = 1.0f;
        UniquePtr<sg::Mesh> sharedMesh            = MakeUnique<sg::Mesh>("shared emissive mesh");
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
        UniquePtr<sg::Mesh> shadeMesh = MakeUnique<sg::Mesh>("transmissive shade mesh");
        shadeMesh->SetAABB(Vec3(-0.25f, -0.25f, 0.0f), Vec3(0.25f, 0.25f, 0.0f));
        UniquePtr<sg::SubMesh> shadeSubMesh = MakeUnique<sg::SubMesh>("shade prim", 0, 3, 3);
        sg::SubMesh*           shadePrim    = shadeSubMesh.Get();
        shadePrim->SetMaterial(1, glassShade.Get());
        shadeMesh->AddSubMesh(shadePrim);

        // Instance 0 (sharedMesh at x=0, z=0.75): no nearby light -> must cast shadows.
        // Instance 1 (sharedMesh at x=2, z=0.75): encloses light 0 -> fixture (no shadows).
        // Instance 2 (boxMesh at x=10, z=1.65): gap 0.40 to light 1 at z=1.0 (<= 0.575 tight bound) -> fixture.
        // Instance 3 (boxMesh at x=10, z=0.05): gap 0.70 to light 1 (<= old 0.866 diag, > 0.575 tight) -> casts shadows.
        // Instance 4 shares instance 1's mesh and fixture classification.
        // Instance 5 (shadeMesh at x=2, z=0.90): non-emissive transmissive shade beside light 0 -> NOT a fixture
        // (stays in shadow BLAS and transmits light via Fresnel rather than being dropped by MarkLightFixtures).
        const Vec3 offsets[6] = {Vec3(0.0f, 0.0f, 0.75f),  Vec3(2.0f, 0.0f, 0.75f), Vec3(10.0f, 0.0f, 1.65f),
                                 Vec3(10.0f, 0.0f, 0.05f), Vec3(2.5f, 0.0f, 0.75f), Vec3(2.0f, 0.0f, 0.90f)};
        HeapVector<UniquePtr<sg::Node>> nodes;
        for (uint32_t instance = 0; instance < 6; ++instance)
        {
            UniquePtr<sg::Node> node = MakeUnique<sg::Node>(instance, "emissive instance");
            node->SetData(instance, glm::translate(Mat4(1.0f), offsets[instance]));
            sg::Mesh* meshPtr = instance == 5                   ? shadeMesh.Get()
                              : (instance < 2 || instance == 4) ? sharedMesh.Get()
                                                                : boxMesh.Get();
            node->AddComponent(meshPtr);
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
        source.AddComponent(std::move(shadeSubMesh));
        source.AddComponent(std::move(shadeMesh));
        source.AddComponent(std::move(emissive));
        source.AddComponent(std::move(glassShade));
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
        EXPECT_TRUE(scene.SubMeshCastsShadows(5, 0, *shadePrim)); // Non-emissive glass shade stays in shadow BLAS.
        const HeapVector<SceneMeshDraw> draws = SnapshotSceneDraws(scene, GI_ALL, true, false);
        ASSERT_EQ(draws.size(), 6u);
        EXPECT_FALSE(draws[4].castsShadows);
        EXPECT_TRUE(draws[5].castsShadows);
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
        EXPECT_EQ(queries.GetBuildStatistics().built, 5u); // Shared & box (caster+fixture each) + transmissive shade caster.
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

void AppendOccluderTestQuad(HeapVector<asset::Vertex>& vertices,
                            HeapVector<uint32_t>&      indices,
                            float                      x0,
                            float                      x1,
                            float                      y0,
                            float                      y1,
                            float                      z)
{
    const uint32_t base = static_cast<uint32_t>(vertices.size());
    const Vec3     p[4]{{x0, y0, z}, {x1, y0, z}, {x1, y1, z}, {x0, y1, z}};
    for (uint32_t i = 0; i < 4; ++i)
    {
        asset::Vertex v{};
        v.pos    = Vec4(p[i], 1.0f);
        v.normal = Vec4(0, 0, -1, 0);
        v.color  = Vec4(1.0f);
        vertices.push_back(v);
    }
    const uint32_t quad[6]{0, 1, 2, 0, 2, 3};
    for (uint32_t idx : quad)
    {
        indices.push_back(base + idx);
    }
}

TEST_P(RayQueryIntegrationTest, LightOccludersSkipTransmissivePaneAndCacheOpaqueFrameBehindIt)
{
    if (device->GetGPUInfo().rayQuery.IsUsable())
    {
        ShaderProgramManager::GetInstance().BuildShaderPrograms(device);
        device->InitializeRendererServer();

        // Point light at origin; full-face clear transmissive glass quad at z = 0.5 in front of a narrow
        // opaque metal bar quad at z = 1.0 (x in [-0.25, 0.25]).
        sg::Scene source;
        source.GetAABB() = sg::AABB(Vec3(-3.0f), Vec3(3.0f));
        HeapVector<asset::Vertex> vertices;
        HeapVector<uint32_t>      indices;
        AppendOccluderTestQuad(vertices, indices, -2.0f, 2.0f, -2.0f, 2.0f, 0.5f);   // Submesh 0: clear glass pane at z = 0.5
        AppendOccluderTestQuad(vertices, indices, -0.25f, 0.25f, -2.0f, 2.0f, 1.0f); // Submesh 1: opaque metal bar at z = 1.0

        UniquePtr<sg::Material> glass        = MakeUnique<sg::Material>("occluder glass pane");
        glass->index                         = 0;
        glass->data.baseColorFactor          = Vec4(1.0f);
        glass->data.materialProperties.z     = 1.0f;
        glass->data.sheenColorTransmission.w = 1.0f;
        UniquePtr<sg::Material> metal        = MakeUnique<sg::Material>("occluder metal frame");
        metal->index                         = 1;
        metal->data.baseColorFactor          = Vec4(0.2f, 0.2f, 0.2f, 1.0f);
        metal->data.metallicFactor           = 1.0f;
        metal->data.materialProperties.z     = 1.0f;

        UniquePtr<sg::Mesh>    glassMesh     = MakeUnique<sg::Mesh>("glass pane");
        UniquePtr<sg::SubMesh> glassSubMesh  = MakeUnique<sg::SubMesh>("glass pane", 0, 6, 6);
        glassSubMesh->SetMaterial(0, glass.Get());
        glassSubMesh->SetBounds(sg::AABB(Vec3(-2, -2, 0.5f), Vec3(2, 2, 0.5f)));
        glassMesh->AddSubMesh(glassSubMesh.Get());
        glassMesh->SetAABB(Vec3(-2, -2, 0.5f), Vec3(2, 2, 0.5f));

        UniquePtr<sg::Mesh>    metalMesh    = MakeUnique<sg::Mesh>("metal bar");
        UniquePtr<sg::SubMesh> metalSubMesh = MakeUnique<sg::SubMesh>("metal bar", 6, 6, 6);
        metalSubMesh->SetMaterial(1, metal.Get());
        metalSubMesh->SetBounds(sg::AABB(Vec3(-0.25f, -2, 1.0f), Vec3(0.25f, 2, 1.0f)));
        metalMesh->AddSubMesh(metalSubMesh.Get());
        metalMesh->SetAABB(Vec3(-0.25f, -2, 1.0f), Vec3(0.25f, 2, 1.0f));

        HeapVector<UniquePtr<sg::Node>> nodes;
        UniquePtr<sg::Node>             glassNode = MakeUnique<sg::Node>(0, "glass node");
        glassNode->SetData(0, Mat4(1.0f));
        glassNode->AddComponent(glassMesh.Get());
        source.AddRenderableNode(glassNode.Get());
        nodes.push_back(std::move(glassNode));
        UniquePtr<sg::Node> metalNode = MakeUnique<sg::Node>(1, "metal node");
        metalNode->SetData(1, Mat4(1.0f));
        metalNode->AddComponent(metalMesh.Get());
        source.AddRenderableNode(metalNode.Get());
        nodes.push_back(std::move(metalNode));
        source.SetNodes(std::move(nodes));
        source.AddComponent(std::move(glassSubMesh));
        source.AddComponent(std::move(glassMesh));
        source.AddComponent(std::move(metalSubMesh));
        source.AddComponent(std::move(metalMesh));
        source.AddComponent(std::move(glass));
        source.AddComponent(std::move(metal));

        sg::Camera camera(Vec3(0, 0, -2), Vec3(0), 1);
        SceneData  data{};
        data.pScene      = &source;
        data.pVertices   = vertices.data();
        data.numVertices = static_cast<uint32_t>(vertices.size());
        data.pIndices    = indices.data();
        data.numIndices  = static_cast<uint32_t>(indices.size());
        data.pCamera     = &camera;
        asset::PrepareScenePlacement(source, asset::ScenePlacement::PreserveAuthored);
        RenderScene scene(device, data);
        ASSERT_TRUE(scene.Init());
        ASSERT_TRUE(scene.Update());

        SceneRayQuery                    queries(device);
        const uint32_t                   cacheBytes = MaxSceneLights * 6u * 16u * 16u * 3u * sizeof(Vec4);
        RHIFlags<RHIBufferUsageFlagBits> cacheUsage;
        cacheUsage.SetFlags(RHIBufferUsageFlagBits::eStorageBuffer, RHIBufferUsageFlagBits::eTransferSrcBuffer);
        RHIBuffer* cache    = Buffer(cacheBytes, cacheUsage, nullptr, RHIBufferAllocateType::eGPU);
        RHIBuffer* readback = Buffer(cacheBytes, RHIFlags<RHIBufferUsageFlagBits>(RHIBufferUsageFlagBits::eTransferDstBuffer),
                                     nullptr, RHIBufferAllocateType::eCPURead);
        SceneUniformData lighting{};
        lighting.lightInfo.x               = 1;
        lighting.lights[0].positionRange   = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
        lighting.lights[0].directionType.w = 1.0f;
        lighting.lights[0].colorIntensity  = Vec4(1.0f);
        lighting.lights[0].coneShadow.z    = 1.0f;
        VoxelGIUniformData gi{};
        gi.gridMinVoxelSize.w = 1.0f;

        HeapVector<Vec4> inlineCache;
        const uint32_t   backends = SupportsHybridRayTracingPipeline(device->GetGPUInfo()) ? 2u : 1u;
        for (uint32_t backend = 0; backend < backends; ++backend)
        {
            SCOPED_TRACE(backend);
            const bool   pipeline = backend == 1u;
            RenderGraph& graph    = *device->GetCurrentFrameRDG();
            ASSERT_TRUE(graph.Begin());
            ASSERT_TRUE(queries.BuildRenderGraph(scene));
            RDGComputePassDesc    compute;
            RDGRayTracingPassDesc rays;
            RDGDispatchPassDesc&  build =
                pipeline ? static_cast<RDGDispatchPassDesc&>(rays) : static_cast<RDGDispatchPassDesc&>(compute);
            build.SetShaderProgramName(pipeline ? "LightOccludersPipelineSP" : "LightOccludersSP");
            build.SetPassTag("LightOccludersTransmissiveSkip");
            queries.BindInputs(build, scene);
            build.BindValue("uGISettings", gi);
            build.BindValue("uSceneData", lighting);
            build.BindStorageBuffer("LightOccluders", cache, RDGContentGuarantee::eFullWrite);
            if (pipeline)
            {
                rays.SetShaderGroups({{RHIRayTracingShaderGroupType::eRayGeneration, 0},
                                      {RHIRayTracingShaderGroupType::eMiss, 1},
                                      {RHIRayTracingShaderGroupType::eHit, kUnusedRayTracingShader, 2, 3}});
                graph.AddRayTracingPass(std::move(rays)).RecordPassCommands([](RDGPassCmdEncoder& encoder) {
                    encoder.TraceRays(16, 16, MaxSceneLights * 6);
                });
            }
            else
            {
                graph.AddComputePass(std::move(compute)).RecordPassCommands([](RDGPassCmdEncoder& encoder) {
                    encoder.Dispatch(2, 2, MaxSceneLights * 6);
                });
            }
            graph.AddTransferPass("ReadTransmissiveOccluderCache").CopyBuffer(cache, readback, {0, 0, cacheBytes}).NeverCull();
            ASSERT_TRUE(graph.End()) << graph.GetResult().message;
            ASSERT_TRUE(device->ExecuteRenderGraph(graph));
            queries.OnRenderGraphExecuted(RenderFrameResult::eSubmitted);
            device->WaitForIdle();

            const Vec4* records = reinterpret_cast<const Vec4*>(readback->Map());
            ASSERT_NE(records, nullptr);
            // Face 4 is +Z (axis = 4 / 2 = 2, even -> +1). Each texel occupies 3 Vec4s (origin, edge1, edge2).
            constexpr uint32_t kFaceZPosBase = 4u * 16u * 16u;
            // Side texel (x=1, y=8): passes ONLY through clear glass at z=0.5 -> must NOT be cached.
            const Vec4 sideOrigin = records[(kFaceZPosBase + 8u * 16u + 1u) * 3u];
            EXPECT_FLOAT_EQ(sideOrigin.w, 0.0f);
            // Center texel (x=8, y=8): passes through clear glass at z=0.5 and hits opaque metal bar at z=1.0.
            const Vec4 centerOrigin = records[(kFaceZPosBase + 8u * 16u + 8u) * 3u];
            EXPECT_FLOAT_EQ(centerOrigin.w, 1.0f);
            EXPECT_NEAR(centerOrigin.z, 1.0f, 1e-4f);

            if (!pipeline)
            {
                inlineCache.resize(cacheBytes / sizeof(Vec4));
                std::memcpy(inlineCache.data(), records, cacheBytes);
            }
            else
            {
                EXPECT_EQ(std::memcmp(records, inlineCache.data(), cacheBytes), 0);
            }
            readback->Unmap();
            device->NextFrame();
        }
        queries.Destroy();
        scene.Destroy();
    }
    else
    {
        GTEST_SKIP() << "Ray queries unavailable on this device";
    }
}

TEST_P(RayQueryIntegrationTest, SecondaryHitExtensionsHitStreamParityAndRuntimeMaterialEdits)
{
    if (device->GetGPUInfo().rayQuery.IsUsable())
    {
        struct ScopedHitStream
        {
            explicit ScopedHitStream(bool value) : previous(RenderConfig::GetInstance().hybridHitStream)
            {
                RenderConfig::GetInstance().hybridHitStream = value;
            }
            ~ScopedHitStream()
            {
                RenderConfig::GetInstance().hybridHitStream = previous;
            }
            bool previous;
        };

        ShaderProgramManager::GetInstance().BuildShaderPrograms(device);
        device->InitializeRendererServer();
        ShaderProgramManager::GetInstance().StoreProgram(
            ZEN_NEW() ComputeFileSP(device, "RayHitLightingCheckSP", "VoxelGI/Calibration/ray_hit_lighting_check.comp.spv"));
        ShaderProgramManager::GetInstance().StoreProgram(ZEN_NEW() ComputeFileSP(
            device, "RayHitLightingCheckStreamSP", "VoxelGI/Calibration/ray_hit_lighting_check.comp.stream.spv"));
        const bool hasPipeline = SupportsHybridRayTracingPipeline(device->GetGPUInfo());
        if (hasPipeline)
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
            HeapVector<ShaderProgram::StageFile> streamModules = modules;
            streamModules[3].path                              = "VoxelGI/hybrid_hit.rchit.stream.spv";
            ShaderProgramManager::GetInstance().StoreProgram(
                ZEN_NEW() RayTracingFileSP(device, "RayHitPipelineCheckStreamSP", streamModules));
        }

        // 6 triangles:
        // 0: receiver 0 at (0, 0, 0) (tests unlit, then diffuseTransmission)
        // 1: receiver 1 at (2, 0, 0) (tests high-IOR specular dielectric)
        // 2: resting coplanar Blend decal (alpha=0.5) at (4, 0, 0.001) on opaque backing 5 -> IsRestingDecal == true
        // 3: freestanding Blend pane (alpha=0.35) at (0, 0, 0.75) above receiver 0 -> IsRestingDecal == false, transmits
        // 4: mutable blocker at (2, 0, 0.75) above receiver 1 -> flipped opaque <-> clear thin glass at runtime
        // 5: opaque backing receiver at (4, 0, 0) underneath resting decal 2
        sg::Scene source;
        source.GetAABB() = sg::AABB(Vec3(-1), Vec3(5, 1, 2));
        asset::Vertex                   vertices[18]{};
        uint32_t                        indices[18]{};
        const Vec3                      centers[6] = {Vec3(0, 0, 0),     Vec3(2, 0, 0),     Vec3(4, 0, 0.001f),
                                                      Vec3(0, 0, 0.75f), Vec3(2, 0, 0.75f), Vec3(4, 0, 0)};
        const float                     radii[6]   = {0.5f, 0.5f, 0.3f, 0.35f, 0.35f, 0.5f};
        HeapVector<UniquePtr<sg::Node>> nodes;
        for (uint32_t part = 0; part < 6; ++part)
        {
            const float cx = centers[part].x;
            const float r  = radii[part];
            for (uint32_t corner = 0; corner < 3; ++corner)
            {
                const uint32_t idx   = part * 3 + corner;
                vertices[idx].pos    = Vec4(cx
                                                + (corner == 0   ? -r
                                                   : corner == 1 ? r
                                                                 : 0.0f),
                                            corner == 2 ? r : -r, centers[part].z, 1.0f);
                vertices[idx].normal = Vec4(0, 0, 1, 0);
                vertices[idx].color  = Vec4(1.0f);
                indices[idx]         = idx;
            }
            UniquePtr<sg::Material> mat    = MakeUnique<sg::Material>("ext test mat");
            mat->index                     = part;
            mat->data.metallicFactor       = 0.0f;
            mat->data.materialProperties.z = 1.0f;
            if (part == 0)
            {
                mat->data.baseColorFactor      = Vec4(0.8f, 0.4f, 0.2f, 1.0f);
                mat->data.materialProperties.y = 1.0f; // KHR_materials_unlit
            }
            else if (part == 1)
            {
                mat->data.baseColorFactor    = Vec4(1.0f);
                mat->data.specularColorIor.w = 3.0f; // IOR = 3.0 -> F0 = 0.25 -> diffuse reflectance = 0.75
            }
            else if (part == 2)
            {
                mat->data.baseColorFactor     = Vec4(0.2f, 0.2f, 0.2f, 0.5f);
                mat->data.surfaceProperties.y = static_cast<float>(sg::AlphaMode::Blend);
            }
            else if (part == 3)
            {
                mat->data.baseColorFactor     = Vec4(1.0f, 1.0f, 1.0f, 0.35f);
                mat->data.surfaceProperties.y = static_cast<float>(sg::AlphaMode::Blend);
            }
            else
            {
                mat->data.baseColorFactor = Vec4(1.0f);
            }
            UniquePtr<sg::Mesh>    mesh    = MakeUnique<sg::Mesh>("ext mesh");
            UniquePtr<sg::SubMesh> subMesh = MakeUnique<sg::SubMesh>("ext submesh", part * 3, 3, 3);
            subMesh->SetMaterial(part, mat.Get());
            subMesh->SetBounds(sg::AABB(Vec3(cx - r, -r, centers[part].z), Vec3(cx + r, r, centers[part].z)));
            mesh->AddSubMesh(subMesh.Get());
            mesh->SetAABB(Vec3(cx - r, -r, centers[part].z), Vec3(cx + r, r, centers[part].z));
            UniquePtr<sg::Node> node = MakeUnique<sg::Node>(part, "ext node");
            node->SetData(part, Mat4(1.0f));
            node->AddComponent(mesh.Get());
            source.AddRenderableNode(node.Get());
            nodes.push_back(std::move(node));
            source.AddComponent(std::move(subMesh));
            source.AddComponent(std::move(mesh));
            source.AddComponent(std::move(mat));
        }
        source.SetNodes(std::move(nodes));

        sg::Camera camera(Vec3(0, 0, 0.25f), Vec3(0), 1);
        SceneData  data{};
        data.pScene      = &source;
        data.pVertices   = vertices;
        data.numVertices = 18;
        data.pIndices    = indices;
        data.numIndices  = 18;
        data.pCamera     = &camera;
        asset::PrepareScenePlacement(source, asset::ScenePlacement::PreserveAuthored);
        RenderScene scene(device, data);
        ASSERT_TRUE(scene.Init());
        ASSERT_TRUE(scene.SetVoxelBounds(sg::AABB(Vec3(20), Vec3(21))));

        // Resting coplanar decal on receiver 0 must be detected; freestanding low-alpha pane must NOT be.
        EXPECT_TRUE(scene.IsRestingDecal(2, 0));
        EXPECT_FALSE(scene.IsRestingDecal(3, 0));
        // Move the decal away, then bring its backing underneath on a later commit.
        Mat4 moved(1.0f);
        moved[3].x = 2.0f;
        ASSERT_TRUE(scene.SetInstanceTransform(2, moved));
        ASSERT_TRUE(scene.Update());
        EXPECT_FALSE(scene.IsRestingDecal(2, 0));
        ASSERT_TRUE(scene.SetInstanceTransform(5, moved));
        ASSERT_TRUE(scene.Update());
        EXPECT_TRUE(scene.IsRestingDecal(2, 0));
        ASSERT_TRUE(scene.SetInstanceEnabled(5, false));
        ASSERT_TRUE(scene.Update());
        EXPECT_FALSE(scene.IsRestingDecal(2, 0));
        ASSERT_TRUE(scene.SetInstanceEnabled(5, true));
        ASSERT_TRUE(scene.SetInstanceTransform(2, Mat4(1)));
        ASSERT_TRUE(scene.SetInstanceTransform(5, Mat4(1)));
        ASSERT_TRUE(scene.Update());
        EXPECT_TRUE(scene.IsRestingDecal(2, 0));
        asset::Vertex separated[] = {vertices[15], vertices[16], vertices[17]};
        for (asset::Vertex& vertex : separated)
        {
            vertex.pos.z -= .25f;
        }
        ASSERT_TRUE(scene.UpdateVertices(15, {separated, 3}));
        ASSERT_TRUE(scene.Update());
        EXPECT_FALSE(scene.IsRestingDecal(2, 0));
        ASSERT_TRUE(scene.UpdateVertices(15, {vertices + 15, 3}));
        ASSERT_TRUE(scene.Update());
        EXPECT_TRUE(scene.IsRestingDecal(2, 0));

        RHITextureCreateInfo envInfo;
        envInfo.type  = RHITextureType::eCube;
        envInfo.width = envInfo.height = 1;
        envInfo.arrayLayers            = 6;
        envInfo.format                 = DataFormat::eR32G32B32A32SFloat;
        envInfo.usageFlags.SetFlags(RHITextureUsageFlagBits::eSampled, RHITextureUsageFlagBits::eTransferDst);
        RHITexture* environment = device->CreateTexture(envInfo);
        textures.push_back(environment);
        const Vec3 sky(0.4f, 0.8f, 1.0f);
        const Vec4 envPixels[6] = {Vec4(sky, 1), Vec4(sky, 1), Vec4(sky, 1), Vec4(sky, 1), Vec4(sky, 1), Vec4(sky, 1)};
        RHIBuffer* upload =
            Buffer(sizeof(envPixels), RHIFlags<RHIBufferUsageFlagBits>(RHIBufferUsageFlagBits::eTransferSrcBuffer), envPixels);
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
        RHISampler*   sampler = device->CreateSampler({});
        SceneRayQuery queries(device);

        // Scenarios:
        // 0: Unlit surface 0 + IOR 3.0 surface 1 + freestanding alpha=0.35 pane (col 0) + opaque blocker (col 1)
        // 1: Diffuse transmission on surface 0 (black baseColor + back-hemisphere sky)
        // 2: Runtime UpdateMaterial flips blocker 4 from opaque -> clear thin glass (transmission = 1.0)
        // 3: Runtime UpdateMaterial flips blocker 4 from clear thin glass -> opaque (transmission = 0.0)
        for (uint32_t scenario = 0; scenario < 5; ++scenario)
        {
            SCOPED_TRACE(scenario);
            if (scenario == 1)
            {
                sg::MaterialData diffTrans               = scene.GetMaterialsData()[0];
                diffTrans.materialProperties.y           = 0.0f;
                diffTrans.baseColorFactor                = Vec4(0.0f, 0.0f, 0.0f, 1.0f);
                diffTrans.diffuseTransmissionColorFactor = Vec4(0.5f, 1.0f, 0.25f, 0.8f);
                ASSERT_TRUE(scene.UpdateMaterial(0, diffTrans));
            }
            else if (scenario == 2)
            {
                sg::MaterialData glass         = scene.GetMaterialsData()[4];
                glass.sheenColorTransmission.w = 1.0f;
                ASSERT_TRUE(scene.UpdateMaterial(4, glass));
            }
            else if (scenario == 3)
            {
                sg::MaterialData opaque         = scene.GetMaterialsData()[4];
                opaque.sheenColorTransmission.w = 0.0f;
                ASSERT_TRUE(scene.UpdateMaterial(4, opaque));
            }
            else if (scenario == 4)
            {
                sg::MaterialData shell         = scene.GetMaterialsData()[4];
                shell.sheenColorTransmission.w = 1.0f;
                shell.volumeIridescence.x      = 0.2f;
                shell.specularColorIor.w       = 1.5f;
                shell.baseColorFactor          = Vec4(.25f, .64f, 1.0f, 1.0f);
                ASSERT_TRUE(scene.UpdateMaterial(4, shell));
            }
            ASSERT_TRUE(scene.Update());

            Vec4           baseline[6]{};
            const uint32_t modeCount = hasPipeline ? 4u : 2u;
            for (uint32_t mode = 0; mode < modeCount; ++mode)
            {
                SCOPED_TRACE(mode);
                const bool      hitStream = (mode & 1u) != 0u;
                const bool      pipeline  = mode >= 2u;
                ScopedHitStream scopedStream(hitStream);

                RenderGraph& graph = *device->GetCurrentFrameRDG();
                ASSERT_TRUE(graph.Begin());
                ASSERT_TRUE(queries.BuildRenderGraph(scene));
                if (mode == 0 && (scenario == 2 || scenario == 3))
                {
                    EXPECT_GT(queries.GetBuildStatistics().built, 0u);
                }
                if (scenario == 0 && mode == 0)
                {
                    for (uint32_t face = 0; face < 6; ++face)
                    {
                        RHIBufferTextureCopyRegion region;
                        region.bufferOffset = face * sizeof(Vec4);
                        region.textureSize  = RHIOffset3D(1);
                        region.textureSubresources.aspect.SetFlag(RHITextureAspectFlagBits::eColor);
                        region.textureSubresources.baseArrayLayer = face;
                        graph.AddTransferPass("UploadExtTestEnv").CopyBufferToTexture(upload, environment, region);
                    }
                }
                VoxelGIUniformData gi{};
                gi.gridMinVoxelSize = Vec4(20, 20, 20, 0.01f);
                gi.volume           = Vec4(1, 1, 1, 1);
                gi.limits.z         = 1;
                gi.lighting         = Vec4(0, 1, 0, 1);
                SceneUniformData lighting{};
                lighting.environment            = Vec4(1, 0, 1, 0);
                lighting.environmentOrientation = Vec4(0, 0, 0, 1);

                RDGComputePassDesc    compute;
                RDGRayTracingPassDesc rays;
                RDGDispatchPassDesc&  pass =
                    pipeline ? static_cast<RDGDispatchPassDesc&>(rays) : static_cast<RDGDispatchPassDesc&>(compute);
                pass.SetShaderProgramName(pipeline ? (hitStream ? "RayHitPipelineCheckStreamSP" : "RayHitPipelineCheckSP")
                                                   : (hitStream ? "RayHitLightingCheckStreamSP" : "RayHitLightingCheckSP"));
                pass.SetPassTag("SecondaryHitExtensionsCheck");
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
                         {RHIRayTracingShaderGroupType::eHit, kUnusedRayTracingShader, kUnusedRayTracingShader, 5}});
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
                graph.AddTransferPass("ReadExtCheck").CopyBuffer(output, readback, {0, 0, 6 * sizeof(Vec4)}).NeverCull();
                ASSERT_TRUE(graph.End()) << graph.GetResult().message;
                const bool succeeded = device->ExecuteRenderGraph(graph);
                queries.OnRenderGraphExecuted(succeeded ? RenderFrameResult::eSubmitted : RenderFrameResult::eFailed);
                ASSERT_TRUE(succeeded);
                device->WaitForIdle();

                const Vec4* values = reinterpret_cast<const Vec4*>(readback->Map());
                ASSERT_NE(values, nullptr);
                if (mode == 0)
                {
                    std::memcpy(baseline, values, sizeof(baseline));
                }
                else
                {
                    for (uint32_t i = 0; i < 6; ++i)
                    {
                        EXPECT_NEAR(values[i].x, baseline[i].x, 1e-4f) << i;
                        EXPECT_NEAR(values[i].y, baseline[i].y, 1e-4f) << i;
                        EXPECT_NEAR(values[i].z, baseline[i].z, 1e-4f) << i;
                        EXPECT_NEAR(values[i].w, baseline[i].w, 1e-4f) << i;
                    }
                }
                if (scenario == 0)
                {
                    // Unlit returns exact baseColor (zero diffuse sky).
                    EXPECT_NEAR(values[0].x, 0.8f, 1e-4f);
                    EXPECT_NEAR(values[0].y, 0.4f, 1e-4f);
                    EXPECT_NEAR(values[0].z, 0.2f, 1e-4f);
                    // High-IOR (3.0 -> F0 = 0.25) receiver 1 reflects 0.75 * sky (or 0 if sky ray hits opaque blocker 4).
                    // Note: opaque blocker 4 at z=0.75 above receiver 1 partially shades receiver 1's upward hemisphere;
                    // verify it never exceeds 0.75 * sky.
                    EXPECT_LE(values[1].z, 0.75f * sky.z + 1e-3f);
                    // Freestanding alpha=0.35 blend above col 0 transmits (not hard occluded); opaque blocker above col 1 blocks.
                    EXPECT_FLOAT_EQ(values[2].y, 0.0f);
                    EXPECT_FLOAT_EQ(values[3].y, 1.0f);
                }
                else if (scenario == 1)
                {
                    // Diffuse transmission on black-base receiver 0 receives back-hemisphere sky radiance (~0.96 * 0.8 * color * sky).
                    EXPECT_GT(values[0].y, 0.5f);
                    EXPECT_NEAR(values[0].x / values[0].y, 0.5f * sky.x / sky.y, 1e-3f);
                    EXPECT_NEAR(values[0].z / values[0].y, 0.25f * sky.z / sky.y, 1e-3f);
                }
                else if (scenario == 2)
                {
                    // Blocker 4 flipped opaque -> clear thin glass: HardwareOccluded flips 1 -> 0!
                    EXPECT_FLOAT_EQ(values[3].y, 0.0f);
                    // Receiver 1 with blocker 4 now transmissive (IOR 3.0 -> F0 = 0.25) receives sky through clear glass.
                    EXPECT_GT(values[1].z, 0.65f * sky.z);
                    EXPECT_LE(values[1].z, 0.75f * sky.z + 1e-3f);
                }
                else if (scenario == 3)
                {
                    // Blocker 4 flipped clear thin glass -> opaque: HardwareOccluded returns to 1!
                    EXPECT_FLOAT_EQ(values[3].y, 1.0f);
                }
                else if (scenario == 4)
                {
                    // This segment crosses only the outward-facing boundary of the tinted volume.
                    EXPECT_NEAR(values[5].y, .96f * .5f, 1e-4f);
                    EXPECT_NEAR(values[5].z, .96f * .8f, 1e-4f);
                    EXPECT_NEAR(values[5].w, .96f, 1e-4f);
                }
                readback->Unmap();
                device->NextFrame();
            }
        }
        queries.Destroy();
        scene.Destroy();
    }
    else
    {
        GTEST_SKIP() << "Ray queries unavailable on this device";
    }
}
