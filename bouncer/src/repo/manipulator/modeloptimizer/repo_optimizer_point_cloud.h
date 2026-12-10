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

#include "../../core/model/collection/repo_scene.h"
#include <repo/core/model/bson/repo_bson.h>
#include <repo/manipulator/modelconvertor/export/repo_point_cloud_export_abstract.h>
#include "../../core/handler/database/repo_query.h"
#include "../../lib/datastructure/repo_structs.h"
#include "../../core/handler/fileservice/repo_blob_files_handler.h"
#include <repo/core/model/bson/repo_node_streaming_point.h>
#include <filesystem>
#include <atomic>
#include <mutex>

namespace repo {
	namespace manipulator {
		namespace modeloptimizer {
			
			#define REPO_PC_OPTIMISATION_SPLITS 5
			#define REPO_PC_SUBSAMPLE_SPLITS 6 // Equivalent to Schuetz et al's 7, since we do children individually, which would be another split


			class OctreeNode 
			{
			public:

				OctreeNode()
				{
					//  Used for unit tests
				}

				OctreeNode(int splits, std::vector<uint8_t> treePosition, repo::lib::RepoBounds bounds);

				void insert(std::vector<uint8_t> treePosition, const repo::core::model::PointData& point);

				void addNode(std::vector<uint8_t> treePosition, std::unique_ptr<OctreeNode> node);

				OctreeNode* getNode(std::vector<uint8_t> treePosition);

				bool isLeaf()
				{
					for (int i = 0; i < 8; i++)
						if (children[i] != nullptr)
							return false;
					return true;
				}

				std::vector<uint8_t> nodeTreePosition;
				repo::lib::RepoBounds nodeBounds;
				std::array<std::unique_ptr<OctreeNode>, 8> children;

				// Point data
				std::unique_ptr<std::vector<repo::core::model::PointData>> points;

				// Location of the point data if it has been offloaded to a TemporaryPointStore
				bool pointsOffloaded = false;
				uint64_t offloadOffset = 0;
				uint64_t offloadCount = 0;
			};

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

			// Single temporary file used to offload the point data of OctreeNodes
			// and load it back on demand. Thread-safe.
			class TemporaryPointStore
			{
			public:
				TemporaryPointStore(const std::filesystem::path& path);

				// Writes the node's points to the file and releases them from memory
				void offload(OctreeNode* node);

				// Restores the node's points from the file, if they were offloaded
				void load(OctreeNode* node);

			private:
				// Plain on-disk representation of a PointData
				struct PackedPoint
				{
					double x, y, z;
					float r, g, b, a;
				};

				SelfDeletingTempFile file;
				std::atomic<uint64_t> writePosition{ 0 };
			};

			class Octree
			{
			public:
				Octree(int splits, repo::lib::RepoBounds bounds, std::vector<uint8_t> rootPos);

				void project(const repo::core::model::PointData& point);

				void subsampleTree(
					repo::manipulator::modelconvertor::AbstractPointCloudExport* exporter,
					TemporaryPointStore* store = nullptr);

				void addNode(std::unique_ptr<OctreeNode> node, std::vector<uint8_t> nodePosition);

				OctreeNode* getRoot() {
					return root.get();
				}

				OctreeNode* getNode(std::vector<uint8_t> treePosition);

				std::unique_ptr<OctreeNode> moveRoot() {
					return std::move(this->root);
				}

				std::vector<uint8_t> getRootPosition() {
					return rootPosition;
				}

			private:
				repo::lib::RepoBounds treeBounds;
				std::unique_ptr<OctreeNode> root;
				int treeSplits;
				float cellLength;
				int noCells;
				std::vector<uint8_t> rootPosition;

				void subsample(
					repo::manipulator::modelconvertor::AbstractPointCloudExport* exporter,
					OctreeNode* node,
					TemporaryPointStore* store);

			};

			class PointCloudOptimizer {

			public:
				PointCloudOptimizer(
					repo::core::handler::AbstractDatabaseHandler* handler,
					repo::manipulator::modelconvertor::AbstractPointCloudExport* exporter,
					int numThreads
				);

				void processScene(
					std::string database,
					std::string collection,
					repo::lib::RepoUUID revId,
					repo::lib::RepoBounds cloudBounds
				);

			private:
				repo::core::handler::AbstractDatabaseHandler* handler;
				repo::manipulator::modelconvertor::AbstractPointCloudExport* exporter;
				int numThreads;

				std::unique_ptr<OctreeNode> processChunk(
					std::string database,
					std::string collection,
					repo::core::model::StreamingPointNode* chunk);
			};


		} // modeloptimizer
	} // manipulator
} // repo