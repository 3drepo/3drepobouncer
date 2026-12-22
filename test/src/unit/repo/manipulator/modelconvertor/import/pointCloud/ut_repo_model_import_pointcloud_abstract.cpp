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
#include <repo/lib/datastructure/repo_matrix.h>
#include <repo/lib/repo_exception.h>
#include <repo/manipulator/modelconvertor/import/repo_model_import_point_cloud_abstract.h>
#include <repo/manipulator/modelutility/repo_scene_manager.h>
#include <test/src/unit/repo_test_utils.h>
#include <test/src/unit/repo_test_matchers.h>
#include <test/src/unit/repo_test_point_utils.h>
#include <test/src/unit/repo_test_revision_utils.h>
#include <map>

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

 const int numPoints = 2000;
	auto bounds = repo::lib::RepoBounds(
		repo::lib::RepoVector3D64(0, 0, 0),
		repo::lib::RepoVector3D64(128, 128, 128));
	std::vector<repo::core::model::PointData> points;
	auto addPoint = [&points](const repo::lib::RepoVector3D64& position)
	{
		const auto n = points.size();
		points.emplace_back(position, repo::lib::repo_color4d_t(
			static_cast<float>(n % 8) / 8.0f,
			static_cast<float>((n / 8) % 8) / 8.0f,
			static_cast<float>((n / 64) % 8) / 8.0f, 1.0f));
	};

	// Anchor the cubic bounds and populate one octant densely enough to split
	// at several levels, while keeping each deepest cell below the limit.
	addPoint(bounds.min());
	addPoint(bounds.max());
	for (int i = 0; i < 1797; ++i)
	{
		addPoint(repo::lib::RepoVector3D64(
			4 + 8 * (i % 8),
			4 + 8 * ((i / 8) % 8),
			4 + 8 * ((i / 64) % 8)));
	}
	// A separate octant holds exactly the limit; another holds one more,
	// distributed across two children so it must split.
	for (int i = 0; i < 100; ++i)
		addPoint(repo::lib::RepoVector3D64(96, 16, 16));
	for (int i = 0; i < 101; ++i)
		addPoint(repo::lib::RepoVector3D64(i < 50 ? 16 : 48, 80, 16));
	ASSERT_THAT(points.size(), Eq(numPoints));
	ASSERT_THAT(AbstractPointCloudImport::calculateChunkLimit(numPoints), Eq(100));
	mockImporter->createTestData(std::move(points), bounds.min());

	// "Import" the model
	uint8_t errMsg;
	auto handler = getHandler();
	auto scene = std::unique_ptr<repo::core::model::RepoScene>(
		mockImporter->importModel("", "", handler, errMsg));

	// Check scene
	ASSERT_THAT(scene, Ne(nullptr));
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

  // Verify the expected octree layout and point counts at and above the chunk limit.
	repo::core::handler::database::query::RepoQueryBuilder filter;
	filter.append(repo::core::handler::database::query::Eq(REPO_NODE_REVISION_ID, revId));
	filter.append(repo::core::handler::database::query::Eq(REPO_NODE_LABEL_TYPE, std::string(REPO_NODE_TYPE_POINT)));
	auto cursor = handler->findCursorByCriteria(TESTDB, project + "." + REPO_COLLECTION_SCENE, filter);
	std::map<std::vector<uint8_t>, int> chunkCounts;
	for (auto bson : *cursor)
	{
		auto treePosition = bson.getByteArray(REPO_NODE_POINT_LABEL_TREE_POSITION);
		EXPECT_TRUE(chunkCounts.emplace(treePosition, bson.getIntField(REPO_NODE_POINT_LABEL_POINTS_COUNT)).second);
	}
	EXPECT_THAT(chunkCounts, Contains(Pair(std::vector<uint8_t>({ 5 }), 100)));
	EXPECT_THAT(chunkCounts, Contains(Pair(std::vector<uint8_t>({ 7, 4 }), 50)));
	EXPECT_THAT(chunkCounts, Contains(Pair(std::vector<uint8_t>({ 7, 5 }), 51)));
	EXPECT_THAT(chunkCounts, Not(Contains(Key(std::vector<uint8_t>({ 7 })))));
	EXPECT_THAT(chunkCounts, Not(Contains(Key(std::vector<uint8_t>({ 4 })))));
	EXPECT_TRUE(std::any_of(chunkCounts.begin(), chunkCounts.end(), [](const auto& chunk)
		{ return chunk.first.size() >= 3; }));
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

TEST(PointCloudImportAbstract, ReorientationMatchesMatrixWithUnitScaling)
{
	const repo::lib::RepoMatrix rotation(std::vector<double>{
		1, 0, 0, 0,
		0, 0, 1, 0,
		0, -1, 0, 0,
		0, 0, 0, 1 });
	const std::vector<repo::core::model::PointData> input{
		{ repo::lib::RepoVector3D64(-3, 5, -8), repo::lib::repo_color4d_t(1, 0, 0, 1) },
		{ repo::lib::RepoVector3D64(2, -4, 7), repo::lib::repo_color4d_t(0, 1, 0, 1) },
		{ repo::lib::RepoVector3D64(0, 1.5, -2.5), repo::lib::repo_color4d_t(0, 0, 1, 1) },
		{ repo::lib::RepoVector3D64(1, -2, 3), repo::lib::repo_color4d_t(1, 1, 0, 1) }
	};

	for (bool reorient : { false, true })
	{
		SCOPED_TRACE(reorient ? "reoriented" : "raw");
		auto revId = repo::lib::RepoUUID::createUUID();
		std::string project = reorient ? "ScaledReorientedPoints" : "ScaledRawPoints";
		ModelImportConfig config(revId, TESTDB, project);
		config.targetUnits = repo::lib::ModelUnits::MILLIMETRES;
	   TestPCImport importer(config, reorient, repo::lib::ModelUnits::METRES);
		importer.createTestData(input, repo::lib::RepoVector3D64());

		uint8_t errMsg = 255;
		auto scene = std::unique_ptr<repo::core::model::RepoScene>(
			importer.importModel("", "", getHandler(), errMsg));
		ASSERT_THAT(scene, Ne(nullptr));
		ASSERT_THAT(errMsg, Eq(0));

		const auto expectedOffset = reorient
			? repo::lib::RepoVector3D64(-3000, -8000, -5000)
			: repo::lib::RepoVector3D64(-3000, -4000, -8000);
		EXPECT_THAT(scene->getWorldOffset(), ElementsAre(expectedOffset.x, expectedOffset.y, expectedOffset.z));
		EXPECT_THAT(scene->getSceneBoundingBox().min(), Eq(repo::lib::RepoVector3D64(0, 0, 0)));
		EXPECT_THAT(scene->getSceneBoundingBox().max(), Eq(repo::lib::RepoVector3D64(15000, 15000, 15000)));

		// Compare stored positions against the original matrix operation after scaling and shifting.
		std::vector<std::vector<float>> expectedPoints;
		for (auto point : input)
		{
			if (reorient)
				point.position = rotation * point.position;
			point.position = point.position * 1000.0 - expectedOffset;
			GenericPoint generic{};
			generic.push(point);
			expectedPoints.push_back(generic.data);
		}

		std::vector<std::vector<float>> actualPoints;
		for (const auto& point : getPointsFromDatabase(TESTDB, project, revId))
			actualPoints.push_back(point.data);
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