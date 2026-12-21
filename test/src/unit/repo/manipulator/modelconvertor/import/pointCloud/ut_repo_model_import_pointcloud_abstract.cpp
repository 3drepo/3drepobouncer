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

#include <gtest/gtest.h>
#include <repo/lib/repo_exception.h>
#include <repo/manipulator/modelconvertor/import/repo_model_import_point_cloud_abstract.h>
#include <repo/manipulator/modelutility/repo_scene_manager.h>
#include <test/src/unit/repo_test_utils.h>
#include <test/src/unit/repo_test_matchers.h>
#include <test/src/unit/repo_test_point_utils.h>
#include <test/src/unit/repo_test_revision_utils.h>

using namespace repo::manipulator::modelconvertor;
using namespace repo::test::utils::point;
using namespace testing;

#define TESTDB "PCImportTestAbstract"

TEST(PointCloudImportAbstract, MainTest)
{
	// Create settings for importer
	auto revId = repo::lib::RepoUUID::createUUID();
	std::string project = "ChunkingTest";
	ModelImportConfig config(revId, TESTDB, project);

	// Create mock importer
	auto mockImporter = std::make_unique<TestPCImport>(config);

	// Parameters for mock importer
	int numPoints = REPO_PC_CHUNKING_MAXPOINTS * 10;
	auto bounds = repo::lib::RepoBounds(makeRandomRepoVector(), makeRandomRepoVector());

	// Create test data in mock importer
	mockImporter->createTestData(numPoints, bounds);

	// "Import" the model
	uint8_t errMsg;
	auto handler = getHandler();
	auto scene = mockImporter->importModel("", "", handler, errMsg);

	// Check scene
	EXPECT_THAT(scene, Ne(nullptr));
	EXPECT_THAT(errMsg, Eq(0));
	EXPECT_THAT(scene->getSceneGeometryType(), Eq(repo::core::model::RepoScene::SceneGeometryType::POINTCLOUD));

	// Check that the bounding box set in the scene is cubic
	auto cloudBounds = scene->getSceneBoundingBox();
	auto cloudDims = cloudBounds.size();
	double cloudMaxDim = std::max(cloudDims.x, std::max(cloudDims.y, cloudDims.z));
	double tolerance = cloudMaxDim * 1e-6; // scale-aware tolerance for floating point error
	EXPECT_THAT(cloudDims.x, DoubleNear(cloudMaxDim, tolerance));
	EXPECT_THAT(cloudDims.y, DoubleNear(cloudMaxDim, tolerance));
	EXPECT_THAT(cloudDims.z, DoubleNear(cloudMaxDim, tolerance));

	// Compare the point clouds as it was imported with the test
	// data the mock importer created.
	bool compResult = comparePointClouds(
		TESTDB,
		project,
		revId,
		mockImporter.get());
	EXPECT_TRUE(compResult);

	// Now check whether the chunks are correct
	// This means the following:
	// - point limit is adhered to
	// - number of attribute values and points is equivalent
	// - all points in a chunk fit into its bounding box
	// - the bounding boxes are cubic
	// - the length of the sides of the bounding box is correct for their tree level
	// - the bounding box is correctly placed in relation to its tree level and the overall bounds

	// First, calculate expected bounds
	auto dims = bounds.max() - bounds.min();
	double maxDim = std::max(dims.x, std::max(dims.y, dims.z));
	auto expectedBounds = repo::lib::RepoBounds(repo::lib::RepoVector3D64(), repo::lib::RepoVector3D64(maxDim, maxDim, maxDim));

	// Now test the chunks
	checkChunkCorrectness(
		TESTDB,
		project,
		revId,
		expectedBounds,
		AbstractPointCloudImport::calculateChunkLimit(numPoints));
}

TEST(PointCloudImportAbstract, ChunkLimitBoundaries)
{
	EXPECT_THAT(AbstractPointCloudImport::calculateChunkLimit(19), Eq(0));
	EXPECT_THAT(AbstractPointCloudImport::calculateChunkLimit(20), Eq(1));
	EXPECT_THAT(AbstractPointCloudImport::calculateChunkLimit(39), Eq(1));
	EXPECT_THAT(AbstractPointCloudImport::calculateChunkLimit(40), Eq(2));

	const int64_t capThreshold = static_cast<int64_t>(REPO_PC_CHUNKING_MAXPOINTS) * 20;
	EXPECT_THAT(AbstractPointCloudImport::calculateChunkLimit(capThreshold - 1), Eq(REPO_PC_CHUNKING_MAXPOINTS - 1));
	EXPECT_THAT(AbstractPointCloudImport::calculateChunkLimit(capThreshold), Eq(REPO_PC_CHUNKING_MAXPOINTS));
	EXPECT_THAT(AbstractPointCloudImport::calculateChunkLimit(capThreshold + 20), Eq(REPO_PC_CHUNKING_MAXPOINTS));
	EXPECT_THAT(AbstractPointCloudImport::calculateChunkLimit(9223372036854775807LL), Eq(REPO_PC_CHUNKING_MAXPOINTS));
}

// Each test imports and commits its own point cloud, then fetches the revision
// into a fresh scene. This separates persistence coverage from the optional
// end-to-end asset generation check.
class PointCloudRevisionTest : public testing::Test
{
protected:
	void SetUp() override
	{
		handler = getHandler();
		revision = repo::lib::RepoUUID::createUUID();
		project = testing::getRandomString();
		testing::makeRevisionNode(handler, TESTDB, project, revision);
		ModelImportConfig config(revision, TESTDB, project);
		TestPCImport importer(config);
		importer.createTestData(2, repo::lib::RepoBounds(
			repo::lib::RepoVector3D64(10, 20, 30),
			repo::lib::RepoVector3D64(18, 24, 32)));

		uint8_t errMsg = 255;
		auto imported = std::unique_ptr<repo::core::model::RepoScene>(
			importer.importModel("", "", handler, errMsg));
		ASSERT_THAT(imported, Ne(nullptr));
		ASSERT_THAT(errMsg, Eq(0));
		bounds = imported->getSceneBoundingBox();
		imported->commit(handler);
		imported.reset();

		fetched.reset(manager.fetchScene(handler.get(), TESTDB, project, revision, false, true));
		ASSERT_THAT(fetched, Ne(nullptr));
	}

	std::shared_ptr<repo::core::handler::MongoDatabaseHandler> handler;
	repo::lib::RepoUUID revision;
	std::string project;
	repo::lib::RepoBounds bounds;
	repo::manipulator::modelutility::SceneManager manager;
   std::unique_ptr<repo::core::model::RepoScene> fetched;
};

// The geometry type selects the optimiser; the original bounds define its octree root.
TEST_F(PointCloudRevisionTest, RestoresGeometryAfterFetchingRevision)
{
	ASSERT_THAT(fetched->getSceneGeometryType(), Eq(repo::core::model::RepoScene::SceneGeometryType::POINTCLOUD));
	EXPECT_THAT(fetched->getSceneBoundingBox(), Eq(bounds));
}

// Persistence is tested in all builds; exporting requires the optional asset generator.
#ifdef REPO_ASSET_GENERATOR_SUPPORT
TEST_F(PointCloudRevisionTest, GenerateAssetsAfterFetchingRevision)
{
	repo::manipulator::modelutility::WebBufferConfig webConfig;
	webConfig.numThreads = 1;
	ASSERT_TRUE(manager.generateWebViewBuffers(fetched.get(), ExportType::REPO, handler.get(), webConfig));
	auto fileManager = handler->getFileManager();
	auto collection = project + "." + REPO_COLLECTION_STASH_POINTCLOUDS;
	auto hierarchy = fileManager->getFile(TESTDB, collection,
		revision.toString() + "/" + REPO_DOCUMENT_ID_SUFFIX_PC_HIERARCHY,
		repo::core::handler::fileservice::FileManager::Encoding::None);
	auto octree = fileManager->getFile(TESTDB, collection,
		revision.toString() + "/" + REPO_DOCUMENT_ID_SUFFIX_PC_OCTREE,
		repo::core::handler::fileservice::FileManager::Encoding::None);
	EXPECT_FALSE(hierarchy.empty());
	EXPECT_FALSE(octree.empty());
}
#endif

TEST(PointCloudImportAbstract, EmptyInputThrows)
{
	auto revId = repo::lib::RepoUUID::createUUID();
	ModelImportConfig config(revId, TESTDB, "EmptyInput");
	TestPCImport importer(config);

	uint8_t errMsg = 0;
	EXPECT_THROW(importer.importModel("", "", getHandler(), errMsg), repo::lib::RepoException);
}

TEST(PointCloudImportAbstract, ImportsWithAndWithoutReorientation)
{
	for (bool reorient : { false, true })
	{
		SCOPED_TRACE(reorient ? "reoriented" : "raw");

		auto revId = repo::lib::RepoUUID::createUUID();
		std::string project = reorient ? "ReorientedPoints" : "RawPoints";
		ModelImportConfig config(revId, TESTDB, project);
		TestPCImport importer(config, reorient);

		auto inputBounds = repo::lib::RepoBounds(
			repo::lib::RepoVector3D64(10, 20, 30),
			repo::lib::RepoVector3D64(18, 24, 32));
		importer.createTestData(2, inputBounds);

		uint8_t errMsg = 255;
		auto scene = std::unique_ptr<repo::core::model::RepoScene>(
			importer.importModel("", "", getHandler(), errMsg));

		ASSERT_THAT(scene, Ne(nullptr));
		EXPECT_THAT(errMsg, Eq(0));
		EXPECT_THAT(scene->getSceneGeometryType(), Eq(repo::core::model::RepoScene::SceneGeometryType::POINTCLOUD));

		std::vector<double> expectedOffset = reorient
			? std::vector<double>{ 10, 30, -24 }
		: std::vector<double>{ 10, 20, 30 };
		EXPECT_THAT(scene->getWorldOffset(), ElementsAreArray(expectedOffset));

		auto sceneBounds = scene->getSceneBoundingBox();
		EXPECT_THAT(sceneBounds.min(), Eq(repo::lib::RepoVector3D64(0, 0, 0)));
		EXPECT_THAT(sceneBounds.max(), Eq(repo::lib::RepoVector3D64(8, 8, 8)));

		const auto& input = importer.getTestData();
		ASSERT_THAT(input.size(), Eq(2));

		std::vector<repo::lib::RepoVector3D64> expectedPositions = reorient
			? std::vector<repo::lib::RepoVector3D64>{
			repo::lib::RepoVector3D64(0, 0, 4),
				repo::lib::RepoVector3D64(8, 2, 0) }
		: std::vector<repo::lib::RepoVector3D64>{
			repo::lib::RepoVector3D64(0, 0, 0),
			repo::lib::RepoVector3D64(8, 4, 2) };

		std::vector<std::vector<float>> expectedPoints;
		for (size_t i = 0; i < input.size(); i++)
		{
			GenericPoint point{};
			point.push(repo::core::model::PointData(expectedPositions[i], input[i].colour));
			expectedPoints.push_back(point.data);
		}

		auto importedPoints = getPointsFromDatabase(TESTDB, project, revId);
		std::vector<std::vector<float>> actualPoints;
		for (const auto& point : importedPoints)
		{
			actualPoints.push_back(point.data);
		}

		EXPECT_THAT(actualPoints, UnorderedElementsAreArray(expectedPoints));
	}
}

TEST(PointCloudImportAbstract, ChunkLimitFormula)
{
	EXPECT_THAT(AbstractPointCloudImport::calculateChunkLimit(0), Eq(0));
	EXPECT_THAT(AbstractPointCloudImport::calculateChunkLimit(100), Eq(5));
	EXPECT_THAT(AbstractPointCloudImport::calculateChunkLimit(4'000'000), Eq(200'000));
	EXPECT_THAT(AbstractPointCloudImport::calculateChunkLimit(20'000'000), Eq(1'000'000));
	EXPECT_THAT(AbstractPointCloudImport::calculateChunkLimit(200'000'000), Eq(REPO_PC_CHUNKING_MAXPOINTS));
}