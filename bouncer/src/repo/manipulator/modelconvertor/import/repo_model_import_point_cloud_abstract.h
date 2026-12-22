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

#include "repo_model_import_abstract.h"
#include "repo/core/model/bson/repo_node_point.h"
#include "repo/manipulator/modelutility/repo_scene_builder.h"
#include "repo/lib/point_cloud/repo_point_cloud_utils.h"
#include "repo/lib/point_cloud/repo_temporary_point_store.h"
#include <cstdint>
#include <algorithm>

namespace repo {
	namespace manipulator {
		namespace modelconvertor {

			#define REPO_PC_CHUNKING_DEPTH 7
			#define REPO_PC_CHUNKING_MAXPOINTS 10000000


			class AbstractPointCloudImport : public AbstractModelImport
			{
			public:

				/**
				* Create AbstractModelImport with specific settings
				* @param settings
				*/
				AbstractPointCloudImport(const ModelImportConfig& settings);

				/**
				* Default Deconstructor
				* NOTE: The destructor will destroy the settings object referenced
				* in this object!
				*/
				virtual ~AbstractPointCloudImport();

				/**
				* Import model from a given file
				* @param path to the file
				* @param name of the file
				* @param database handler
				* @param error message if failed
				* @return returns a populated RepoScene upon success
				*/
				repo::core::model::RepoScene* importModel(std::string filePath, std::string fileName, std::shared_ptr<repo::core::handler::AbstractDatabaseHandler> handler, uint8_t& errMsg);

				bool appliesUnitConversion() const override { return true; }

				static int64_t calculateChunkLimit(int64_t allPoints)
				{
					int64_t limit = allPoints / 20;
					return std::min(limit, static_cast<int64_t>(REPO_PC_CHUNKING_MAXPOINTS));
				}

			protected:

				// Can be set by child to use raw input instead of rotating it by 270 degrees on the X axis
				bool reorientPoints = true;

				// To be implemented by the children
				virtual bool getNextPoint(repo::core::model::PointData& point) = 0;
				virtual void resetReader() = 0;
				virtual void loadFile(std::string filePath) = 0;

			private:

				int steps = 0;
				double stepLength = 0.f;

				repo::lib::RepoBounds bounds;

				repo::lib::RepoUUID rootNodeId;

				std::vector<int> counters;

				std::vector<std::unique_ptr<repo::core::model::PointNode>> nodes;
				std::vector<int> nodeIndices;

				int64_t chunkLimit = 0;

				// Holds point batches of nodes that are still being filled
				std::shared_ptr<repo::lib::pointcloud::TemporaryPointStore> pointStore;

				void createNode(
					repo::lib::RepoBounds bounds,
					std::vector<uint8_t>& treePosition,
					int numPoints);

				void mergeCells(std::vector<uint8_t> treePosition, int& numPoints, bool& cellsMergedBelow);

				void mergeCells();

				void updateLeaves(
					std::vector<uint8_t>& treePosition,
					int nodeIndex,
					int pointCount);

				void createRootNode(repo::manipulator::modelutility::RepoSceneBuilder* builder);

				bool getNextPoint(repo::core::model::PointData& point, bool reorient, double unitsScale);
			};
		} // namespace modelconvertor
	} // namespace manipulator
} // namespace repo