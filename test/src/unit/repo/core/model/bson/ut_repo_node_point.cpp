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
#include <gmock/gmock.h>
#include <gtest/gtest-matchers.h>

#include <repo/core/model/bson/repo_node_point.h>
#include <repo/lib/point_cloud/repo_temporary_point_store.h>
#include <filesystem>
#include <thread>
#include <repo/core/model/bson/repo_bson_builder.h>
#include <repo/core//model/bson/repo_bson_factory.h>

#include "../../../../repo_test_utils.h"
#include "../../../../repo_test_point_utils.h"
#include "../../../../repo_test_matchers.h"

using namespace repo::core::model;
using namespace repo::test::utils::point;
using namespace testing;

TEST(PointNodeTest, EmptyConstructor)
{
	PointNode empty;

	EXPECT_FALSE(empty.getNumPoints());
	EXPECT_EQ(NodeType::POINT, empty.getTypeAsEnum());
}

TEST(PointNodeTest, TypeTest)
{
	PointNode node;

	EXPECT_EQ(REPO_NODE_TYPE_POINT, node.getType());
	EXPECT_EQ(NodeType::POINT, node.getTypeAsEnum());
}

TEST(PointNodeTest, PositionDependentTest)
{
	PointNode node;
	// Point Node should always be position dependent
	EXPECT_TRUE(node.positionDependant());
}

static void PointNodeTestDeserialise(point_data data)
{
	comparePointNode(data, PointNode(pointNodeTestBSONFactory(data)));
}

TEST(PointNodeTest, Deserialise)
{
	PointNodeTestDeserialise(point_data(false, false, 0, 100, 1));
	PointNodeTestDeserialise(point_data(false, false, 0, 100, 2));
	PointNodeTestDeserialise(point_data(false, false, 0, 100, 3));

	PointNodeTestDeserialise(point_data(false, false, 0, 100, 1));
	PointNodeTestDeserialise(point_data(false, false, 2, 100, 2));
	PointNodeTestDeserialise(point_data(false, false, 3, 100, 3));

	PointNodeTestDeserialise(point_data(true, false, 0, 100, 1));
	PointNodeTestDeserialise(point_data(false, true, 2, 100, 2));
	PointNodeTestDeserialise(point_data(true, true, 3, 100, 3));
}

TEST(PointNodeTest, Serialise)
{
	PointNode node;

	EXPECT_THAT(((RepoBSON)node).getUUIDField(REPO_LABEL_ID), Eq(node.getUniqueID()));
	EXPECT_THAT(((RepoBSON)node).hasField(REPO_NODE_LABEL_SHARED_ID), IsFalse());
	EXPECT_THAT(((RepoBSON)node).getStringField(REPO_NODE_LABEL_TYPE), Eq("point"));
	EXPECT_THAT(((RepoBSON)node).hasField(REPO_NODE_LABEL_PARENTS), IsFalse());
	EXPECT_THAT(((RepoBSON)node).hasField(REPO_NODE_LABEL_NAME), IsFalse());
	EXPECT_THAT(((RepoBSON)node).hasField(REPO_NODE_POINT_LABEL_BOUNDING_BOX), IsTrue());
	EXPECT_THAT(((RepoBSON)node).hasField(REPO_NODE_POINT_LABEL_POINTS_COUNT), IsFalse());
	EXPECT_THAT(((RepoBSON)node).hasField(REPO_NODE_POINT_LABEL_POINTS), IsFalse());
	EXPECT_THAT(((RepoBSON)node).hasField(REPO_NODE_POINT_LABEL_COLOURS), IsFalse());
	EXPECT_THAT(((RepoBSON)node).hasField(REPO_NODE_POINT_LABEL_TREE_POSITION), IsFalse());

	node.setSharedID(repo::lib::RepoUUID::createUUID());
	EXPECT_THAT(((RepoBSON)node).getUUIDField(REPO_NODE_LABEL_SHARED_ID), Eq(node.getSharedID()));

	node.addParent(repo::lib::RepoUUID::createUUID());
	node.addParent(repo::lib::RepoUUID::createUUID());
	EXPECT_THAT(((RepoBSON)node).getUUIDFieldArray(REPO_NODE_LABEL_PARENTS), node.getParentIDs());

	node.changeName("MyName");
	EXPECT_THAT(((RepoBSON)node).getStringField(REPO_NODE_LABEL_NAME), Eq(node.getName()));

	// We consider colour a mandatory attribute, so refuse serialisation without it
	node.setPoints(makePointPositions(100));
	EXPECT_THROW(
		{
			((RepoBSON)node).getIntField(REPO_NODE_POINT_LABEL_POINTS_COUNT);
		},
		repo::lib::RepoException
	);

	// In the same way, colours without points cannot be serialised
	node.setPoints(std::vector<repo::lib::RepoVector3D>());
	node.setColourAttributes(makeColourAttributes(100));
	EXPECT_THROW(
		{
			((RepoBSON)node).getIntField(REPO_NODE_POINT_LABEL_POINTS_COUNT);
		},
		repo::lib::RepoException
	);

	// We also refuse serialisation if the number of points and colour attributes diverge
	node.setPoints(makePointPositions(100));
	node.setColourAttributes(makeColourAttributes(101));
	EXPECT_THROW(
		{
			((RepoBSON)node).getIntField(REPO_NODE_POINT_LABEL_POINTS_COUNT);
		},
		repo::lib::RepoException
	);

	node.setPoints(makePointPositions(100));
	node.setColourAttributes(makeColourAttributes(100));
	((RepoBSON)node).getIntField(REPO_NODE_POINT_LABEL_POINTS_COUNT), Eq(node.getNumPoints());
	std::vector<repo::lib::RepoVector3D> points;
	((RepoBSON)node).getBinaryFieldAsVector(REPO_NODE_POINT_LABEL_POINTS, points);
	std::vector<repo::lib::repo_color4d_t> colourAttributes;
	((RepoBSON)node).getBinaryFieldAsVector(REPO_NODE_POINT_LABEL_COLOURS, colourAttributes);
	EXPECT_THAT(colourAttributes, ElementsAreArray(node.getColourAttributes()));

	auto min = makeRandomRepoVector();
	auto max = makeRandomRepoVector();
	repo::lib::RepoBounds bounds = repo::lib::RepoBounds(min, max);
	node.setBoundingBox(bounds);
	EXPECT_THAT(((RepoBSON)node).getBoundsField(REPO_NODE_POINT_LABEL_BOUNDING_BOX), Eq(node.getBoundingBox()));

	node.setTreePosition(makeTreePosition(3));
	EXPECT_THAT(((RepoBSON)node).getByteArray(REPO_NODE_POINT_LABEL_TREE_POSITION), ElementsAreArray(node.getTreePosition()));
}

static std::shared_ptr<repo::lib::pointcloud::TemporaryPointStore> makeTestStore()
{
	return std::make_shared<repo::lib::pointcloud::TemporaryPointStore>(
		std::filesystem::temp_directory_path() /
		(repo::lib::RepoUUID::createUUID().toString() + "_ut_pointStore.bin"));
}

TEST(TemporaryPointStoreTest, WriteReadRoundTrip)
{
	auto store = makeTestStore();

	std::vector<repo::lib::pointcloud::PackedPoint> a, b;
	for (int i = 0; i < 1000; i++)
		a.push_back({ (double)i, i * 2.0, i * 3.0, 0.1f, 0.2f, 0.3f, 1.0f });
	for (int i = 0; i < 10; i++)
		b.push_back({ -(double)i, 0.5, 1e9 + i, 1.0f, 0.0f, 0.5f, 0.25f });

	auto regionA = store->write(a);
	auto regionB = store->write(b);
	auto empty = store->write({});

	EXPECT_THAT(regionA.count, Eq(1000u));
	EXPECT_THAT(regionB.count, Eq(10u));
	EXPECT_THAT(empty.count, Eq(0u));

	// Regions must not overlap, and can be read back in any order
	EXPECT_THAT(regionB.offset, Ge(regionA.offset + regionA.count * sizeof(repo::lib::pointcloud::PackedPoint)));

	auto readB = store->read(regionB);
	auto readA = store->read(regionA);
	EXPECT_THAT(store->read(empty).size(), Eq(0u));

	ASSERT_THAT(readA.size(), Eq(a.size()));
	ASSERT_THAT(readB.size(), Eq(b.size()));
	EXPECT_EQ(0, memcmp(a.data(), readA.data(), a.size() * sizeof(repo::lib::pointcloud::PackedPoint)));
	EXPECT_EQ(0, memcmp(b.data(), readB.data(), b.size() * sizeof(repo::lib::pointcloud::PackedPoint)));
}

TEST(TemporaryPointStoreTest, ConcurrentWrites)
{
	auto store = makeTestStore();

	const int numThreads = 8;
	std::vector<repo::lib::pointcloud::PointRegion> regions(numThreads);
	{
		std::vector<std::jthread> threads;
		for (int t = 0; t < numThreads; t++)
		{
			threads.emplace_back([&, t]
			{
				std::vector<repo::lib::pointcloud::PackedPoint> points;
				for (int i = 0; i < 5000; i++)
					points.push_back({ (double)t, (double)i, 0, 0, 0, 0, 1 });
				regions[t] = store->write(points);
			});
		}
	}

	for (int t = 0; t < numThreads; t++)
	{
		auto points = store->read(regions[t]);
		ASSERT_THAT(points.size(), Eq(5000u));
		for (int i = 0; i < 5000; i++)
		{
			ASSERT_THAT(points[i].x, Eq((double)t));
			ASSERT_THAT(points[i].y, Eq((double)i));
		}
	}
}

static PointNode makeOffloadTestNode(
	std::shared_ptr<repo::lib::pointcloud::TemporaryPointStore> store,
	int numPoints)
{
	PointNode node;
	if (store)
		node.setTemporaryPointStore(store);
	for (int i = 0; i < numPoints; i++)
	{
		// Integer valued so the values are exact in single precision
		node.addPoint(PointData(
			repo::lib::RepoVector3D64(i, i % 100, i % 7),
			repo::lib::repo_color4d_t((i % 256) / 255.0f, 0.5f, 0.25f, 1.0f)));
	}
	return node;
}

TEST(PointNodeTest, OffloadBelowLimitStaysResident)
{
	auto node = makeOffloadTestNode(makeTestStore(), REPO_PC_NODE_MAX_RESIDENT_POINTS - 1);
	EXPECT_THAT(node.getNumPoints(), Eq(REPO_PC_NODE_MAX_RESIDENT_POINTS - 1));
	EXPECT_THAT(node.getPoints().size(), Eq(REPO_PC_NODE_MAX_RESIDENT_POINTS - 1));
}

TEST(PointNodeTest, OffloadKeepsResidentPointsBounded)
{
	int total = REPO_PC_NODE_MAX_RESIDENT_POINTS * 2 + 123;
	auto node = makeOffloadTestNode(makeTestStore(), total);

	EXPECT_THAT(node.getNumPoints(), Eq(total));
	EXPECT_THAT(node.getPoints().size(), Lt(REPO_PC_NODE_MAX_RESIDENT_POINTS));
	EXPECT_THAT(node.getColourAttributes().size(), Lt(REPO_PC_NODE_MAX_RESIDENT_POINTS));
}

TEST(PointNodeTest, OffloadSerialiseMatchesInMemory)
{
	int total = REPO_PC_NODE_MAX_RESIDENT_POINTS * 2 + 123;

	auto offloaded = makeOffloadTestNode(makeTestStore(), total);
	auto reference = makeOffloadTestNode(nullptr, total);

	RepoBSON a = (RepoBSON)offloaded;
	RepoBSON b = (RepoBSON)reference;

	EXPECT_THAT(a.getIntField(REPO_NODE_POINT_LABEL_POINTS_COUNT), Eq(total));
	EXPECT_THAT(a.getIntField(REPO_NODE_POINT_LABEL_POINTS_COUNT), Eq(b.getIntField(REPO_NODE_POINT_LABEL_POINTS_COUNT)));

	std::vector<repo::lib::RepoVector3D> pointsA, pointsB;
	a.getBinaryFieldAsVector(REPO_NODE_POINT_LABEL_POINTS, pointsA);
	b.getBinaryFieldAsVector(REPO_NODE_POINT_LABEL_POINTS, pointsB);
	EXPECT_THAT(pointsA, Eq(pointsB));

	std::vector<repo::lib::repo_color4d_t> coloursA, coloursB;
	a.getBinaryFieldAsVector(REPO_NODE_POINT_LABEL_COLOURS, coloursA);
	b.getBinaryFieldAsVector(REPO_NODE_POINT_LABEL_COLOURS, coloursB);
	EXPECT_THAT(coloursA, Eq(coloursB));
}

TEST(PointNodeTest, OffloadExactMultipleOfLimit)
{
	int total = REPO_PC_NODE_MAX_RESIDENT_POINTS * 2;

	auto offloaded = makeOffloadTestNode(makeTestStore(), total);
	EXPECT_THAT(offloaded.getNumPoints(), Eq(total));

	RepoBSON a = (RepoBSON)offloaded;
	std::vector<repo::lib::RepoVector3D> points;
	a.getBinaryFieldAsVector(REPO_NODE_POINT_LABEL_POINTS, points);
	EXPECT_THAT(points.size(), Eq(total));
}

TEST(PointNodeTest, CloneAndTransformOffloadedPoints)
{
	auto matrix = repo::lib::RepoMatrix::translate({ 10, -20, 30 });
	// Exercise two offloaded batches, both at the exact batch boundary and with a resident tail.
	for (int tail : { 0, 123 })
	{
		SCOPED_TRACE(tail);
		int total = REPO_PC_NODE_MAX_RESIDENT_POINTS * 2 + tail;
		auto source = makeOffloadTestNode(makeTestStore(), total);
		auto reference = makeOffloadTestNode(nullptr, total);
		repo::lib::RepoBounds originalBounds;
		for (const auto& point : reference.getPoints())
			originalBounds.encapsulate(point);
		source.setBoundingBox(originalBounds);

		auto transformed = source.cloneAndApplyTransformation(matrix);
		// Serialising the source reloads its batches and detects any writes to shared regions.
		PointNode serialisedSource(static_cast<RepoBSON>(source));
		EXPECT_THAT(serialisedSource.getPoints(), Eq(reference.getPoints()));
		EXPECT_THAT(serialisedSource.getColourAttributes(), Eq(reference.getColourAttributes()));
		EXPECT_THAT(serialisedSource.getBoundingBox(), Eq(originalBounds));

		// Use the fully resident node as the reference for the clone's serialised data and bounds.
		reference.applyTransformation(matrix);
		EXPECT_THAT(transformed.getNumPoints(), Eq(total));
		EXPECT_THAT(transformed.getPoints().size(), Eq(tail));
		PointNode serialisedTransformed(static_cast<RepoBSON>(transformed));
		EXPECT_THAT(serialisedTransformed.getPoints(), Eq(reference.getPoints()));
		EXPECT_THAT(serialisedTransformed.getColourAttributes(), Eq(reference.getColourAttributes()));
		EXPECT_THAT(serialisedTransformed.getBoundingBox(), Eq(reference.getBoundingBox()));
	}
}

class PointNodeWithManualOffload : public PointNode
{
public:
	using PointNode::offloadResidentPoints;
};

static PointNodeWithManualOffload makeEqualityTestNode(
	int total, int changedIndex = -1, bool changeColour = false, bool splitBatches = false)
{
	PointNodeWithManualOffload node;
	node.setTemporaryPointStore(makeTestStore());
	for (int i = 0; i < total; ++i)
	{
		const bool changed = i == changedIndex;
		node.addPoint(PointData(
			repo::lib::RepoVector3D64(i + (changed && !changeColour ? 1 : 0), i % 100, i % 7),
			repo::lib::repo_color4d_t((i % 256) / 255.0f, changed && changeColour ? 0.75f : 0.5f, 0.25f, 1.0f)));
		if (splitBatches && (i + 1 == 123 || i + 1 == 80123))
			node.offloadResidentPoints();
	}
	return node;
}

TEST(PointNodeTest, SEqualAcrossStorageLayouts)
{
	// Exercise both empty resident tails and tails following multiple batches.
	for (int tail : { 0, 123 })
	{
		SCOPED_TRACE(tail);
		int total = REPO_PC_NODE_MAX_RESIDENT_POINTS * 2 + tail;
		auto resident = makeOffloadTestNode(nullptr, total);
		auto offloaded = makeOffloadTestNode(makeTestStore(), total);
		auto split = makeEqualityTestNode(total, -1, false, true);
		EXPECT_TRUE(resident.sEqual(offloaded));
		EXPECT_TRUE(offloaded.sEqual(resident));
		EXPECT_TRUE(offloaded.sEqual(split));
		EXPECT_TRUE(split.sEqual(offloaded));

		for (int changedIndex : { 0, REPO_PC_NODE_MAX_RESIDENT_POINTS - 1, total - 1 })
		{
			SCOPED_TRACE(changedIndex);
			for (bool changeColour : { false, true })
			{
				SCOPED_TRACE(changeColour);
				auto changed = makeEqualityTestNode(total, changedIndex, changeColour);
				EXPECT_FALSE(offloaded.sEqual(changed));
				EXPECT_FALSE(changed.sEqual(resident));
			}
		}
	}
}

TEST(PointNodeTest, SEqualWithIncompleteResidentAttributes)
{
	int total = REPO_PC_NODE_MAX_RESIDENT_POINTS + 2;
	auto resident = makeOffloadTestNode(nullptr, total);
	auto offloaded = makeOffloadTestNode(makeTestStore(), total);

	// The public setters allow incomplete tails; compare both sequences separately.
	auto residentColours = resident.getColourAttributes();
	auto offloadedColours = offloaded.getColourAttributes();
	residentColours.pop_back();
	offloadedColours.pop_back();
	resident.setColourAttributes(residentColours);
	offloaded.setColourAttributes(offloadedColours);
	EXPECT_TRUE(resident.sEqual(offloaded));
	EXPECT_TRUE(offloaded.sEqual(resident));

	offloadedColours.pop_back();
	offloaded.setColourAttributes(offloadedColours);
	EXPECT_FALSE(resident.sEqual(offloaded));
	EXPECT_FALSE(offloaded.sEqual(resident));
}

TEST(PointNodeTest, SEqualTest)
{
	PointNode point;
	RepoNode node;

	EXPECT_FALSE(point.sEqual(node));
	EXPECT_TRUE(point.sEqual(point));

	// Point nodes with different combinations of attributes should not
	// return equal. Different objects with the same configurations however
	// should.

	// Create two lists, with intra-list point nodes being separate but equivalent,
	// and inter-list point nodes being different.

	std::vector<repo::lib::RepoVector3D> emptyP, p;
	std::vector<std::vector<float>> bbox;
	std::vector<repo::lib::repo_color4d_t> emptyCol, cols;
	p.resize(10);
	cols.resize(10);
	bbox.resize(2);
	bbox[0].resize(3);
	bbox[1].resize(3);

	std::vector< std::vector<repo::core::model::PointNode>> pointNodesLists;
	pointNodesLists.resize(2);

	for (int i = 0; i < 2; i++) {

		auto& pointNodes = pointNodesLists[i];

		// Create a set of point nodes with all possible variations, which should result
		// in different formats

		pointNodes.push_back(PointNode()); // empty

		// Different tree levels

		pointNodes.push_back(makeDeterministicPointNode(0));
		pointNodes.push_back(makeDeterministicPointNode(1));
		pointNodes.push_back(makeDeterministicPointNode(2));
		pointNodes.push_back(makeDeterministicPointNode(3));


		// (Different buffer contents)

		// Every time makeDeterministicPointhNode is called it resets the random
		// seed, so the following should create identical copies to the above and
		// each entry will differ only by the calls to setVertices, etc, which
		// continue the random sequence.

		pointNodes.push_back(makeDeterministicPointNode(3));
		pointNodes[pointNodes.size() - 1].setPoints(makePointPositions(100));

		pointNodes.push_back(makeDeterministicPointNode(3));
		pointNodes[pointNodes.size() - 1].setColourAttributes(makeColourAttributes(100));
	}

	for (size_t i = 0; i < pointNodesLists[0].size(); i++)
	{
		auto& pointNode1 = pointNodesLists[0][i];
		auto& pointNode2 = pointNodesLists[1][i];

		// The meshes between the two lists should be the same

		EXPECT_TRUE(pointNode1.sEqual(pointNode2));
	}

	auto& pointNodes = pointNodesLists[0];
	for (size_t i = 0; i < pointNodes.size(); i++)
	{
		auto& outer = pointNodes[i];
		for (size_t j = 0; j < pointNodes.size(); j++)
		{
			if (i != j)
			{
				auto& inner = pointNodes[j];
				EXPECT_FALSE(inner.sEqual(outer));
			}
		}
	}
}