/**
*  Copyright (C) 2026 3D Repo Ltd
*
*  This program is free software: you can redistribute it and/or modify
*  it under the terms of the GNU Affero General Public License as
*  published by the Free Software Foundation, either version 3 of the
*  License, or (at your option) any later version.
*
*  This program is distributed in the hope that it will be useful,
*  but WITHOUT ANY WARRANTY; without even the implied warranty of
*  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
*  GNU Affero General Public License for more details.
*
*  You should have received a copy of the GNU Affero General Public License
*  along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "repo_temporary_point_store.h"
#include "repo/lib/repo_exception.h"
#include <algorithm>
#include <string>
#include <type_traits>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#endif

using namespace repo::lib::pointcloud;

#ifdef _WIN32

SelfDeletingTempFile::SelfDeletingTempFile(const std::filesystem::path& path)
    : path(path)
{
    HANDLE h = ::CreateFileW(
        path.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        CREATE_NEW,
        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
        nullptr);

    if (h == INVALID_HANDLE_VALUE)
        throw repo::lib::RepoException("Could not create temporary file " + path.string() + " (error " + std::to_string(::GetLastError()) + ")");

    handle = h;
}

SelfDeletingTempFile::~SelfDeletingTempFile()
{
    // Closing the last handle deletes the file (FILE_FLAG_DELETE_ON_CLOSE)
    ::CloseHandle(static_cast<HANDLE>(handle));
}

void SelfDeletingTempFile::writeAt(uint64_t offset, const void* data, uint64_t size)
{
    auto ptr = static_cast<const uint8_t*>(data);
    while (size > 0)
    {
        DWORD toWrite = static_cast<DWORD>(std::min<uint64_t>(size, 1u << 30));
        OVERLAPPED ov = {};
        ov.Offset = static_cast<DWORD>(offset & 0xFFFFFFFF);
        ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
        DWORD written = 0;
        if (!::WriteFile(static_cast<HANDLE>(handle), ptr, toWrite, &written, &ov) || written == 0)
            throw repo::lib::RepoException("Failed to write to temporary file " + path.string());
        ptr += written;
        offset += written;
        size -= written;
    }
}

void SelfDeletingTempFile::readAt(uint64_t offset, void* data, uint64_t size)
{
    auto ptr = static_cast<uint8_t*>(data);
    while (size > 0)
    {
        DWORD toRead = static_cast<DWORD>(std::min<uint64_t>(size, 1u << 30));
        OVERLAPPED ov = {};
        ov.Offset = static_cast<DWORD>(offset & 0xFFFFFFFF);
        ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
        DWORD read = 0;
        if (!::ReadFile(static_cast<HANDLE>(handle), ptr, toRead, &read, &ov) || read == 0)
            throw repo::lib::RepoException("Failed to read from temporary file " + path.string());
        ptr += read;
        offset += read;
        size -= read;
    }
}

#else

SelfDeletingTempFile::SelfDeletingTempFile(const std::filesystem::path& path)
    : path(path)
{
    fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
        throw repo::lib::RepoException("Could not create temporary file " + path.string() + " (errno " + std::to_string(errno) + ")");

    // Remove the name immediately. The data lives on while fd is open and is
    // reclaimed by the kernel when the descriptor closes, even on a crash.
    if (::unlink(path.c_str()) != 0)
    {
        int err = errno;
        ::close(fd);
        throw repo::lib::RepoException("Could not unlink temporary file " + path.string() + " (errno " + std::to_string(err) + ")");
    }
}

SelfDeletingTempFile::~SelfDeletingTempFile()
{
    ::close(fd);
}

void SelfDeletingTempFile::writeAt(uint64_t offset, const void* data, uint64_t size)
{
    auto ptr = static_cast<const uint8_t*>(data);
    while (size > 0)
    {
        ssize_t written = ::pwrite(fd, ptr, size, static_cast<off_t>(offset));
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0)
            throw repo::lib::RepoException("Failed to write to temporary file " + path.string());
        ptr += written;
        offset += written;
        size -= written;
    }
}

void SelfDeletingTempFile::readAt(uint64_t offset, void* data, uint64_t size)
{
    auto ptr = static_cast<uint8_t*>(data);
    while (size > 0)
    {
        ssize_t read = ::pread(fd, ptr, size, static_cast<off_t>(offset));
        if (read < 0 && errno == EINTR)
            continue;
        if (read <= 0)
            throw repo::lib::RepoException("Failed to read from temporary file " + path.string());
        ptr += read;
        offset += read;
        size -= read;
    }
}

#endif

TemporaryPointStore::TemporaryPointStore(const std::filesystem::path& path)
    : file(path)
{
}

PointRegion TemporaryPointStore::write(const std::vector<PackedPoint>& points)
{
    static_assert(std::is_trivially_copyable_v<PackedPoint>);

    PointRegion region;
    region.count = points.size();
    uint64_t numBytes = region.count * sizeof(PackedPoint);

    // Reserve a region of the file atomically, then write without locking
    region.offset = writePosition.fetch_add(numBytes);
    if (numBytes > 0)
        file.writeAt(region.offset, points.data(), numBytes);

    return region;
}

std::vector<PackedPoint> TemporaryPointStore::read(const PointRegion& region)
{
    std::vector<PackedPoint> points(region.count);
    if (region.count > 0)
        file.readAt(region.offset, points.data(), region.count * sizeof(PackedPoint));
    return points;
}
