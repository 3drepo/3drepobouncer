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

#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace repo {
    namespace lib {
        namespace pointcloud {

            // Temporary file that is removed by the OS once its last handle is closed,
            // including when the process crashes or is killed.
            // Linux: the file is unlinked straight after creation.
            // Windows: the file is opened with FILE_FLAG_DELETE_ON_CLOSE.
            // Reads and writes use explicit offsets, so concurrent access is safe.
            class SelfDeletingTempFile
            {
            public:
                SelfDeletingTempFile(const std::filesystem::path& path);
                ~SelfDeletingTempFile();

                SelfDeletingTempFile(const SelfDeletingTempFile&) = delete;
                SelfDeletingTempFile& operator=(const SelfDeletingTempFile&) = delete;

                void writeAt(uint64_t offset, const void* data, uint64_t size);
                void readAt(uint64_t offset, void* data, uint64_t size);

            private:
                std::filesystem::path path;
#ifdef _WIN32
                void* handle; // HANDLE
#else
                int fd;
#endif
            };

            // Plain on-disk representation of a point
            struct PackedPoint
            {
                double x, y, z;
                float r, g, b, a;
            };

            // Location of a batch of points within a TemporaryPointStore
            struct PointRegion
            {
                uint64_t offset = 0;
                uint64_t count = 0;
            };

            // Single temporary file used to offload batches of points and load them
            // back on demand. Thread-safe.
            class TemporaryPointStore
            {
            public:
                TemporaryPointStore(const std::filesystem::path& path);

                // Appends the points to the file and returns where they were stored
                PointRegion write(const std::vector<PackedPoint>& points);

                // Reads back a previously written region
                std::vector<PackedPoint> read(const PointRegion& region);

            private:
                SelfDeletingTempFile file;
                std::atomic<uint64_t> writePosition{ 0 };
            };
        }
    }
}
