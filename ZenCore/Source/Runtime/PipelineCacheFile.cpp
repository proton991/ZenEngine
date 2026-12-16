#include "Runtime/PipelineCacheFile.h"
#include "Runtime/RuntimeLaunchSettings.h"
#include "ZenRHI/DynamicRHI.h"
#include "ZenRHI/RHIDeviceDesc.h"
#include "Utils/Errors.h"
#include <fstream>
#if defined(ZEN_WIN32)
#    include <Windows.h>
#else
#    include <fcntl.h>
#    include <sys/file.h>
#    include <sys/stat.h>
#    include <unistd.h>
#endif

namespace zen::runtime
{
namespace
{
// A crashed writer releases its OS lock. Keep the lock file so the inode
// cannot change under another process between open and lock.
class Publisher
{
public:
    explicit Publisher(std::filesystem::path path)
    {
        path += ".lock";
#if defined(ZEN_WIN32)
        m_handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        BY_HANDLE_FILE_INFORMATION info{};
        locked     = m_handle != INVALID_HANDLE_VALUE && GetFileInformationByHandle(m_handle, &info);
        m_identity = uint64_t(info.nFileIndexHigh) << 32 | info.nFileIndexLow;
#else
        m_fd = open(path.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
        struct stat info{};
        locked     = m_fd >= 0 && flock(m_fd, LOCK_EX | LOCK_NB) == 0 && fstat(m_fd, &info) == 0;
        m_identity = info.st_ino;
#endif
    }
    ~Publisher()
    {
#if defined(ZEN_WIN32)
        if (m_handle != INVALID_HANDLE_VALUE)
        {
            CloseHandle(m_handle);
        }
#else
        if (m_fd >= 0)
        {
            close(m_fd);
        }
#endif
    }
    Publisher(const Publisher&)            = delete;
    Publisher& operator=(const Publisher&) = delete;
    bool       locked{};

    bool Write(const std::filesystem::path& path, std::span<const char> bytes) const
    {
        // The OS lock serializes both writers. Only reclaim the staging name
        // tied to this lock file, never a directory glob of unrelated .tmp files.
        std::filesystem::path temporary  = path;
        temporary                       += ".zen-pipeline-part-" + std::to_string(m_identity);
        std::error_code ec;
        if (locked && std::filesystem::is_regular_file(std::filesystem::symlink_status(temporary, ec))
            && std::filesystem::hard_link_count(temporary, ec) == 1)
        {
            std::filesystem::remove(temporary, ec);
        }
        const bool absent = std::filesystem::symlink_status(temporary, ec).type() == std::filesystem::file_type::not_found;
        return locked && absent && WriteRuntimeFileAtomically(path, bytes, temporary);
    }

private:
    uint64_t m_identity{};
#if defined(ZEN_WIN32)
    HANDLE m_handle{};
#else
    int m_fd{-1};
#endif
};
} // namespace

bool PipelineCacheFile::Inspect(const std::filesystem::path& path, Generation& generation)
{
    std::error_code error;
    generation        = {};
    generation.exists = std::filesystem::exists(path, error);
    bool valid        = !error;
    if (generation.exists)
    {
        valid = std::filesystem::is_regular_file(path, error) && !error;
        if (valid)
        {
            generation.size = std::filesystem::file_size(path, error);
            valid           = !error;
        }
        if (valid)
        {
            generation.modified = std::filesystem::last_write_time(path, error);
            valid               = !error;
            // Atomic replacement can preserve both length and timestamp.
#if defined(ZEN_WIN32)
            HANDLE handle =
                CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            BY_HANDLE_FILE_INFORMATION attributes{};
            valid             = valid && handle != INVALID_HANDLE_VALUE && GetFileInformationByHandle(handle, &attributes);
            generation.fileId = (uint64_t(attributes.nFileIndexHigh) << 32) | attributes.nFileIndexLow;
            if (handle != INVALID_HANDLE_VALUE)
            {
                CloseHandle(handle);
            }
#else
            struct stat attributes{};
            valid             = valid && stat(path.c_str(), &attributes) == 0;
            generation.fileId = attributes.st_ino;
#endif
        }
    }
    return valid;
}

bool PipelineCacheFile::Current() const
{
    Generation file;
    Generation marker;
    return m_writable && Inspect(m_path, file) && file == m_original && Inspect(m_recovery, marker) && marker == m_marker;
}

void PipelineCacheFile::Load(const std::string& path, RHIDeviceDesc& descriptor, uint64_t configuration)
{
    FinishCheckpoint(true);
    m_path      = std::filesystem::u8path(path);
    m_location  = path;
    m_recovery  = m_path;
    m_recovery += ".recovery";
    m_rebuild = m_stopped = false;
    m_writable            = Inspect(m_path, m_original) && Inspect(m_recovery, m_marker);
    m_configuration       = configuration;
    UpdateIdentity();
    if (m_writable && m_marker.exists)
    {
        std::ifstream file(m_recovery, std::ios::binary);
        std::string   record;
        if (m_marker.size <= 256)
        {
            record.resize(size_t(m_marker.size));
            file.read(record.data(), std::streamsize(record.size()));
        }
        // Never overwrite an unrelated file at the auxiliary path.
        m_writable = file.good() && record.starts_with("ZenPipeline1 ");
        m_rebuild  = record.starts_with(m_identity + "rebuild ");
        m_stopped  = record.starts_with(m_identity + "stopped ");
    }
    std::vector<uint8_t> bytes; // RHIDeviceDesc takes ownership of this exact buffer.
    const char*          reason = "missing";
    if (!m_writable)
    {
        reason = "metadata or recovery file inaccessible";
    }
    else if (m_rebuild)
    {
        reason = "controlled empty rebuild";
    }
    else if (m_original.exists && (m_original.size == 0 || m_original.size > m_limit))
    {
        reason = "empty or over limit";
    }
    else if (m_original.exists)
    {
        std::ifstream input(m_path, std::ios::binary);
        bytes.resize(size_t(m_original.size));
        if (!input.read(reinterpret_cast<char*>(bytes.data()), std::streamsize(bytes.size())) || !Current())
        {
            bytes.clear();
            m_writable = false;
            reason     = "incomplete read or changed file";
        }
        else
        {
            reason = m_stopped ? "seed read, automatic rebuild stopped" : "seed read";
        }
    }
    descriptor.SetPipelineCacheSeed(std::move(bytes));
    m_status = fmt::format("{} ({} bytes, limit {}) {}", path, m_original.size, m_limit, reason);
    LOGI("Pipeline cache load {}", m_status);
}

bool PipelineCacheFile::WriteRecovery(const char* state, size_t required)
{
    const std::string record = fmt::format("{}{} {}", m_identity, state, required);
    Publisher         publisher(m_path);
    const bool        written = publisher.locked && Current() && publisher.Write(m_recovery, record);
    LOGW("Pipeline cache recovery={} required={} limit={} marker_saved={}", state, required, m_limit, written);
    return written;
}

void PipelineCacheFile::RequestRebuild()
{
    FinishCheckpoint(true);
    const bool saved = WriteRecovery("rebuild", 0);
    m_status =
        fmt::format("{} ({} bytes) {}", m_location, m_original.size, saved ? "rebuild next launch" : "rebuild request failed");
    m_writable &= !saved;
}

void PipelineCacheFile::UpdateIdentity()
{
    m_identity = fmt::format("ZenPipeline1 {} {} {} {} {} {} ", m_configuration, m_limit, m_original.exists, m_original.size,
                             m_original.modified.time_since_epoch().count(), m_original.fileId);
}

PipelineCacheFile::Publication PipelineCacheFile::Publish(std::vector<uint8_t> bytes) const
{
    Publication result{"publisher busy, inaccessible or stale"};
    Publisher   publisher(m_path);
    if (publisher.locked && Current())
    {
        std::error_code                   ec;
        const std::filesystem::space_info space =
            std::filesystem::space(m_path.parent_path().empty() ? "." : m_path.parent_path(), ec);
        if (!ec && space.available < bytes.size())
        {
            result.reason = "insufficient disk space";
        }
        else if (publisher.Write(m_path, {reinterpret_cast<const char*>(bytes.data()), bytes.size()}))
        {
            LOGI("Saved pipeline cache ({} bytes)", bytes.size());
            result.reason = "published";
            if (m_marker.exists && !std::filesystem::remove(m_recovery, ec))
            {
                LOGW("Could not clear pipeline recovery marker: {}", ec.message());
            }
            if (!Inspect(m_path, result.generation))
            {
                result.generation = {};
            }
        }
        else
        {
            result.reason = "write or atomic replacement failed";
        }
    }
    return result;
}

bool PipelineCacheFile::FinishCheckpoint(bool wait)
{
    if (m_writer.valid() && (wait || m_writer.wait_for(std::chrono::seconds(0)) == std::future_status::ready))
    {
        const Publication result = m_writer.get();
        if (result.generation.exists)
        {
            m_original = result.generation;
            UpdateIdentity();
        }
        m_status = fmt::format("{} ({} bytes) checkpoint {}", m_location, m_original.size, result.reason);
        LOGI("Pipeline cache {}", m_status);
    }
    return !m_writer.valid();
}

void PipelineCacheFile::Checkpoint(DynamicRHI& rhi)
{
    if (FinishCheckpoint(false) && m_writable && !m_marker.exists && !rhi.AreSubmissionsBlocked())
    {
        std::vector<uint8_t> bytes;
        size_t               required{};
        const RHIError       error = rhi.SnapshotPipelineCache(m_limit, bytes, &required);
        if (!error.IsFailure() && !bytes.empty() && bytes.size() == required && required <= m_limit)
        {
            m_writer = std::async(std::launch::async, &PipelineCacheFile::Publish, this, std::move(bytes));
        }
        else
        {
            LOGW("Pipeline cache checkpoint failed: {} required={} limit={}", RHIErrorText(error.operation, "length"), required,
                 m_limit);
        }
    }
}

void PipelineCacheFile::Save(DynamicRHI& rhi, bool priorityComplete)
{
    FinishCheckpoint(true);
    std::vector<uint8_t> bytes;
    size_t               required{};
    const char*          reason = "incomplete priority set";
    if (!m_writable || rhi.AreSubmissionsBlocked())
    {
        reason = "read failed, rebuild requested or device unavailable";
    }
    else if (!m_rebuild || priorityComplete)
    {
        const RHIError error = rhi.SnapshotPipelineCache(m_limit, bytes, &required);
        if (error.IsFailure())
        {
            reason = RHIErrorText(error.operation, "snapshot failed");
            if (required > m_limit && !m_stopped)
            {
                if (!WriteRecovery(m_rebuild ? "stopped" : "rebuild", required))
                {
                    reason = "overflow, recovery record could not be published";
                }
            }
        }
        else if (!bytes.empty() && bytes.size() <= m_limit && bytes.size() == required)
        {
            reason = Publish(std::move(bytes)).reason;
        }
        else
        {
            reason = "invalid snapshot length";
        }
    }
    m_status = fmt::format("required={} limit={} old={} result={}", required, m_limit, m_original.size, reason);
    LOGI("Pipeline cache save {}", m_status);
}
} // namespace zen::runtime
