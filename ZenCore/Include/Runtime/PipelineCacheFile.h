#pragma once

#include <filesystem>
#include <string>
#include <future>
#include <vector>

namespace zen
{
class DynamicRHI;
class RHIDeviceDesc;

namespace runtime
{
// One session owns the observed file generation. Only publish a complete snapshot
// if that generation is still current when the publisher lock is acquired.
class PipelineCacheFile
{
public:
    static constexpr size_t kLimit = 128u * 1024u * 1024u;

    explicit PipelineCacheFile(size_t limit = kLimit) : m_limit(limit) {}
    PipelineCacheFile(const PipelineCacheFile&)            = delete;
    PipelineCacheFile& operator=(const PipelineCacheFile&) = delete;
    void               Load(const std::string& path, RHIDeviceDesc& descriptor, uint64_t configuration = 0);
    void               Save(DynamicRHI& rhi, bool priorityComplete = true);
    // Only call at idle, after priority compilation. Snapshot on the owner,
    // then transfer the byte buffer to the writer. Poll or join before reuse.
    void Checkpoint(DynamicRHI& rhi);
    bool FinishCheckpoint(bool wait);
    void RequestRebuild();
    bool Rebuilding() const
    {
        return m_rebuild;
    }
    const std::string& Status() const
    {
        return m_status;
    }

private:
    struct Generation
    {
        uintmax_t                       size{};
        uint64_t                        fileId{};
        std::filesystem::file_time_type modified{};
        bool                            exists{};
        bool                            operator==(const Generation&) const = default;
    };
    static bool Inspect(const std::filesystem::path& path, Generation& generation);
    bool        Current() const;
    bool        WriteRecovery(const char* state, size_t required);

    struct Publication
    {
        const char* reason;
        Generation  generation{};
    };
    Publication Publish(std::vector<uint8_t> bytes) const;
    void        UpdateIdentity();

    size_t                m_limit;
    uint64_t              m_configuration{};
    std::filesystem::path m_path;
    std::filesystem::path m_recovery;
    Generation            m_original;
    Generation            m_marker;
    bool                  m_writable{};
    bool                  m_rebuild{};
    bool                  m_stopped{};
    std::string           m_location;
    std::string           m_identity;
    std::string           m_status;
    // Declared last so destruction waits before releasing the path and generation.
    std::future<Publication> m_writer;
};
} // namespace runtime
} // namespace zen
