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

#include "repo_node_point.h"
#include "repo_bson_builder.h"


using namespace repo::core::model;

PointNode::PointNode() :
	RepoNode()
{
}

PointNode::PointNode(RepoBSON bson) :
	RepoNode(bson)
{
	deserialise(bson);
}

PointNode::~PointNode()
{
}

void PointNode::deserialise(RepoBSON& bson)
{
	if (bson.hasField(REPO_NODE_POINT_LABEL_TREE_POSITION))
		treePosition = bson.getByteArray(REPO_NODE_POINT_LABEL_TREE_POSITION);

	if (bson.hasField(REPO_NODE_POINT_LABEL_BOUNDING_BOX))
		boundingBox = bson.getBoundsField(REPO_NODE_POINT_LABEL_BOUNDING_BOX);

	if (bson.hasBinField(REPO_NODE_POINT_LABEL_POINTS))
	{
		bson.getBinaryFieldAsVector(REPO_NODE_POINT_LABEL_POINTS, points);
	}

	if (bson.hasBinField(REPO_NODE_POINT_LABEL_COLOURS))
	{
		bson.getBinaryFieldAsVector(REPO_NODE_POINT_LABEL_COLOURS, colourAttributes);
	}
}

static void appendBounds(RepoBSONBuilder& builder, const repo::lib::RepoBounds& boundingBox)
{
	 builder.append(REPO_NODE_POINT_LABEL_BOUNDING_BOX, boundingBox);
}

static void appendPoints(RepoBSONBuilder& builder, const std::vector<repo::lib::RepoVector3D>& points)
{
	if (points.size() > 0)
	{
		builder.append(REPO_NODE_POINT_LABEL_POINTS_COUNT, (int32_t)(points.size()));
		builder.appendLargeArray(REPO_NODE_POINT_LABEL_POINTS, points);
	}
}

static void appendColourAttributes(RepoBSONBuilder& builder, const std::vector<repo::lib::repo_color4d_t>& colourAttributes)
{
	if (colourAttributes.size() > 0)
	{
		builder.appendLargeArray(REPO_NODE_POINT_LABEL_COLOURS, colourAttributes);
	}
}

static void appendTreePosition(RepoBSONBuilder& builder, const std::vector<uint8_t>& treePosition)
{
	if (treePosition.size() > 0)
	{
		builder.appendByteArray(REPO_NODE_POINT_LABEL_TREE_POSITION, treePosition);
	}
}

void PointNode::serialise(repo::core::model::RepoBSONBuilder& builder) const
{
	RepoNode::serialise(builder);
	appendBounds(builder, boundingBox);
	appendTreePosition(builder, treePosition);
	
	if (points.size() != colourAttributes.size())
	{
		throw repo::lib::RepoException("Attribute length mismatch on point node serialisation.");
	}

	if (offloadedRegions.empty())
	{
		appendPoints(builder, points);
		appendColourAttributes(builder, colourAttributes);
		return;
	}

	// Reload offloaded batches; the combined copies are released when this function returns
	std::vector<repo::lib::RepoVector3D> allPoints;
	std::vector<repo::lib::repo_color4d_t> allColours;
	allPoints.reserve(getNumPoints());
	allColours.reserve(getNumPoints());
	for (auto& region : offloadedRegions)
	{
		auto packed = store->read(region);
		for (auto& p : packed)
		{
			allPoints.emplace_back((float)p.x, (float)p.y, (float)p.z);
			allColours.emplace_back(p.r, p.g, p.b, p.a);
		}
	}
	allPoints.insert(allPoints.end(), points.begin(), points.end());
	allColours.insert(allColours.end(), colourAttributes.begin(), colourAttributes.end());

	appendPoints(builder, allPoints);
	appendColourAttributes(builder, allColours);
}

PointNode PointNode::cloneAndApplyTransformation(
	const repo::lib::RepoMatrix& matrix) const
{
	PointNode copy = *this;	// Copy the node
	copy.applyTransformation(matrix);
	return copy;
}

void PointNode::applyTransformation(
	const repo::lib::RepoMatrix& matrix)
{
	if (!matrix.isIdentity())
	{
	  repo::lib::RepoBounds transformedBounds;
		std::vector<repo::lib::pointcloud::PointRegion> transformedRegions;
		transformedRegions.reserve(offloadedRegions.size());
		for (const auto& region : offloadedRegions)
		{
			auto packed = store->read(region);
			for (auto& p : packed)
			{
				auto v = matrix * repo::lib::RepoVector3D((float)p.x, (float)p.y, (float)p.z);
				p.x = v.x;
				p.y = v.y;
				p.z = v.z;
				transformedBounds.encapsulate(v);
			}
			// Append to the store so other copies can still read the original region.
			transformedRegions.push_back(store->write(packed));
		}

		for (auto& v : points) {
			v = matrix * v;
		 transformedBounds.encapsulate(v);
		}
	   offloadedRegions.swap(transformedRegions);
		boundingBox = transformedBounds;
	}
}

void PointNode::addPoint(const PointData& point)
{
	points.push_back(point.position);
	colourAttributes.push_back(point.colour);

	if (store && points.size() >= REPO_PC_NODE_MAX_RESIDENT_POINTS)
	{
		offloadResidentPoints();
	}
}

void PointNode::offloadResidentPoints()
{
	std::vector<repo::lib::pointcloud::PackedPoint> packed;
	packed.reserve(points.size());
	for (size_t i = 0; i < points.size(); i++)
	{
		auto& p = points[i];
		auto& c = colourAttributes[i];
		packed.push_back({ p.x, p.y, p.z, c.r, c.g, c.b, c.a });
	}

	offloadedRegions.push_back(store->write(packed));
	offloadedCount += (std::uint32_t)points.size();

	// Release the memory, not just the elements
	std::vector<repo::lib::RepoVector3D>().swap(points);
	std::vector<repo::lib::repo_color4d_t>().swap(colourAttributes);
}

bool PointNode::sEqual(const RepoNode& other) const
{
	auto otherPoint = dynamic_cast<const PointNode*>(&other);
	if (!otherPoint || !(boundingBox == otherPoint->boundingBox) || treePosition != otherPoint->treePosition)
	{
	 return false;
	}

 const size_t pointCount = static_cast<size_t>(offloadedCount) + points.size();
	const size_t colourCount = static_cast<size_t>(offloadedCount) + colourAttributes.size();
	if (pointCount != static_cast<size_t>(otherPoint->offloadedCount) + otherPoint->points.size() ||
		colourCount != static_cast<size_t>(otherPoint->offloadedCount) + otherPoint->colourAttributes.size())
	{
		return false;
	}

	// Read one batch at a time, then the resident tail, regardless of batch boundaries.
	struct Cursor
	{
		const PointNode& node;
		size_t regionIndex = 0;
		size_t batchIndex = 0;
		size_t residentIndex = 0;
		std::vector<repo::lib::pointcloud::PackedPoint> batch;

		void prepare()
		{
			while (batchIndex == batch.size() && regionIndex < node.offloadedRegions.size())
			{
				batch = node.store->read(node.offloadedRegions[regionIndex++]);
				batchIndex = 0;
			}
		}

		repo::lib::RepoVector3D point() const
		{
			if (batchIndex < batch.size())
			{
				const auto& p = batch[batchIndex];
				return repo::lib::RepoVector3D((float)p.x, (float)p.y, (float)p.z);
			}
			return node.points[residentIndex];
		}

		repo::lib::repo_color4d_t colour() const
		{
			if (batchIndex < batch.size())
			{
				const auto& p = batch[batchIndex];
				return repo::lib::repo_color4d_t(p.r, p.g, p.b, p.a);
			}
			return node.colourAttributes[residentIndex];
		}

		void advance()
		{
			if (batchIndex < batch.size())
				++batchIndex;
			else
				++residentIndex;
		}
	};

	Cursor left{ *this }, right{ *otherPoint };
	// Compare the two attribute sequences independently, including incomplete resident tails.
	for (size_t i = 0; i < pointCount || i < colourCount; ++i)
	{
		left.prepare();
		right.prepare();
		if ((i < pointCount && !(left.point() == right.point())) ||
			(i < colourCount && !(left.colour() == right.colour())))
		{
			return false;
		}
		left.advance();
		right.advance();
	}
	return true;
}

size_t PointNode::getSize() const
{
	// Implementation aims to be as quick as possible as we can expect this to
	// be called alot now streaming imports are used.

	size_t size = 0;
	size += points.size() * sizeof(repo::lib::RepoVector3D);
	size += colourAttributes.size() * sizeof(repo::lib::repo_color4d_t);
	size += treePosition.size() * sizeof(uint8_t);
	size += sizeof(*this);
	return size;
}