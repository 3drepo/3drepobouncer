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

#include "repo_optimizer_point_cloud.h"
#include "repo/lib/point_cloud/repo_point_cloud_utils.h"
#include <repo/manipulator/modelconvertor/import/repo_model_import_point_cloud_abstract.h>
#include <queue>
#include <algorithm>
#include <thread>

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

using namespace repo::lib;
using namespace repo::manipulator::modeloptimizer;
using namespace repo::core::handler::database::query;

PointCloudOptimizer::PointCloudOptimizer(
	repo::core::handler::AbstractDatabaseHandler* handler,
	repo::manipulator::modelconvertor::AbstractPointCloudExport* exporter,
	int numThreads)
	:
	handler(handler),
	exporter(exporter),
	numThreads(numThreads ? numThreads : std::thread::hardware_concurrency())
{
}

void PointCloudOptimizer::processScene(
	std::string database,
	std::string collection,
	repo::lib::RepoUUID revId,
	repo::lib::RepoBounds cloudBounds)
{
	repoInfo << "Processing Scene with the Repo Point Cloud Optimiser";

	// Get all PointNodes in their lightweight streaming structure and queue them

	// Create filter
	RepoQueryBuilder filter;
	filter.append(Eq(REPO_NODE_LABEL_TYPE, REPO_NODE_TYPE_POINT));
	filter.append(Eq(REPO_NODE_REVISION_ID, revId));

	// Create Projection
	RepoProjectionBuilder projection;
	projection.excludeField(REPO_NODE_LABEL_ID);
	projection.includeField(REPO_NODE_LABEL_SHARED_ID);
	projection.includeField(REPO_NODE_POINT_LABEL_BOUNDING_BOX);
	projection.includeField(REPO_NODE_POINT_LABEL_POINTS_COUNT);
	projection.includeField(REPO_NODE_LABEL_PARENTS);
	projection.includeField(REPO_NODE_POINT_LABEL_TREE_POSITION);

	// Get cursor
	auto sceneCollection = collection + "." + REPO_COLLECTION_SCENE;
	auto cursor = handler->findCursorByCriteria(database, sceneCollection, filter, projection);

	// Iterate cursor and pack into lighweight point node structure and push them into queue
	auto chunkQueue = std::queue<std::unique_ptr<repo::core::model::StreamingPointNode>>();
	for (auto bson : (*cursor)) {
		auto node = std::make_unique<repo::core::model::StreamingPointNode>(bson);

		// This check is for (future) cases where a previous import is processed again and might have a different chunk depth.
		if (node->getTreePosition().size() > REPO_PC_CHUNKING_DEPTH)
			throw repo::lib::RepoException("Point cloud chunk has a tree position deeper than the optimiser supports. The import and optimiser chunking depths do not match.");

		chunkQueue.push(std::move(node));
	}

	if (chunkQueue.size() == 0)
		throw repo::lib::RepoException("No chunks retrieved for this point cloud. Import aborted.");

	// Before processing, setup the final octree structure
	// Note: When reprocessing a scene that was not imported in this thread, the chunking depth needs to be
	// at least at the level of the deepest chunk. Failing to do this will cause the processing to fail.
	auto octree = Octree(REPO_PC_CHUNKING_DEPTH, cloudBounds, {});

	// Temporary file holding the points of the processed chunk roots until the final pass.
	// A random UUID is added so that concurrent processes working on the same revision
	// (e.g. a retried job) don't collide on the file name and fail to create the file.
	TemporaryPointStore chunkRootStore(
		std::filesystem::temp_directory_path() /
		(revId.toString() + "_" + repo::lib::RepoUUID::createUUID().toString() + "_temporaryChunkRoots.bin"));

	// Mutexes
	std::mutex queueMutex{};
	std::mutex treeMutex{};

	// Error handling. The first exception thrown by any worker is stored here and
	// rethrown on the calling thread once all workers have finished. An exception
	// escaping a thread function would otherwise call std::terminate.
	std::mutex errorMutex{};
	std::exception_ptr firstError = nullptr;
	std::atomic<bool> failed{ false };

	auto chunkProcessingThread = [&]
	{
		try
		{
			// Stop picking up new chunks once any worker has failed
			while (!failed.load())
			{
				// Lock queue, check for chunks, and retrieve one if available
				std::unique_ptr<repo::core::model::StreamingPointNode> chunk;
				{
					std::scoped_lock queueLock{ queueMutex };

					// If we are out of chunks, unlock and terminate
					if (chunkQueue.empty())
					{
						break;
					}

					// Else, we get a chunk
					chunk = std::move(chunkQueue.front());
					chunkQueue.pop();
				}

				// Process chunk
				auto processedNode = processChunk(database, collection, chunk.get());

				// Offload the retained points so they don't stay in memory until the final pass
				chunkRootStore.offload(processedNode.get());

				// After processing, lock overall tree and insert the processed node
				{
					std::scoped_lock treeLock{ treeMutex };
					auto nodePos = chunk->getTreePosition();
					octree.addNode(std::move(processedNode), nodePos);
				}
			}
		}
		catch (...)
		{
			// Keep only the first error, and signal the other workers to stop
			{
				std::scoped_lock errorLock{ errorMutex };
				if (!firstError)
				{
					firstError = std::current_exception();
				}
			}
			failed.store(true);
		}
	};

	// Create and launch the threads.
	// Number of threads comes from the model import config.
	std::vector<std::jthread> threads;
	for (int i = 0; i < numThreads; i++)
		threads.emplace_back(std::jthread(chunkProcessingThread));

	// Wait for all threads to complete
	for (auto& t : threads)
		t.join();

	// Surface any worker failure on the calling thread, before merging
	if (firstError)
	{
		repoError << "Point cloud optimisation failed while processing chunks.";
		std::rethrow_exception(firstError);
	}

	repoInfo << "Finished processing all chunks. Merging trees.";

	// After processing all, subsample the tree again
	octree.subsampleTree(exporter, &chunkRootStore);

	// Then export the root
	exporter->addTreeNode((octree.getRoot()->points.get()), std::vector<uint8_t>());

	// Finalise export
	exporter->finalise();

	repoInfo << "Export finalised";
}

std::unique_ptr<OctreeNode> PointCloudOptimizer::processChunk(
	std::string database,
	std::string collection,
	repo::core::model::StreamingPointNode* chunk)
{
	repoInfo << "Starting processing chunk " << chunk->getSharedId().toString();

	auto sceneCollection = collection + "." + REPO_COLLECTION_SCENE;
	repo::core::handler::fileservice::BlobFilesHandler blobHandler(handler->getFileManager(), database, sceneCollection);

	// Load data

	// Create Filter
	auto filter = Eq(REPO_NODE_LABEL_SHARED_ID, chunk->getSharedId());

	// Create Projection
	RepoProjectionBuilder projection;
	projection.includeField(REPO_NODE_POINT_LABEL_POINTS_COUNT);
	projection.includeField(REPO_LABEL_BINARY_REFERENCE);

	auto node = handler->findOneByCriteria(database, sceneCollection, filter,projection);

	// Load geometry for this node.
	// Placed In its own scope so that buffer can be discarded as soon as it is processed
	{
		auto binRef = node.getBinaryReference();
		auto dataRef = repo::core::handler::fileservice::DataRef::deserialise(binRef);
		auto buffer = blobHandler.readToBuffer(dataRef);

		chunk->loadPointOptimisationData(node, buffer);
	}

	// Create octree with five splits to achieve the 32x32x32 cube
	auto bounds = chunk->getBoundingBox();
	auto octree = Octree(REPO_PC_OPTIMISATION_SPLITS, bounds, chunk->getTreePosition());

	// Project all points into the octree
	auto& points = chunk->getLoadedPoints();
	for (auto& point : points)
	{
		octree.project(point);
	}

	// unload the geometry data from the node since a copy is now in the tree
	chunk->unloadPointOptimisationData();

	// Have the tree perform the subsampling and export
	octree.subsampleTree(exporter);

	repoInfo << "Finished processing chunk " << chunk->getSharedId().toString();

	return octree.moveRoot();
}

OctreeNode::OctreeNode(std::vector<uint8_t> treePosition, repo::lib::RepoBounds bounds)
{
	// Update the tree position
	nodeTreePosition = treePosition;

	// Set node bounds
	nodeBounds = bounds;

	// Initialise point storage
	points = std::make_unique < std::vector<repo::core::model::PointData>>();
}

void OctreeNode::insert(std::vector<uint8_t> treePosition, const repo::core::model::PointData& point)
{
	if (nodeTreePosition == treePosition)
	{
		points->push_back(point);
	}
	else
	{
		int next = treePosition[nodeTreePosition.size()];

		if (children[next] == nullptr)
		{
			auto childPosition = nodeTreePosition;
			childPosition.push_back(next);
			auto childBounds = pointcloud::PointCloudUtils::getChildBoundsByIndex(nodeBounds, next);
			children[next] = std::make_unique<OctreeNode>(childPosition, childBounds);
		}

		children[next]->insert(treePosition, point);
	}
}

void OctreeNode::addNode(std::vector<uint8_t> treePosition, std::unique_ptr<OctreeNode> node)
{
	if (nodeTreePosition.size() == (treePosition.size() - 1))
	{
		// Replace the child with this node.
		int next = treePosition[nodeTreePosition.size()];
		children[next].reset();
		children[next] = std::move(node);
	}
	else {
		int next = treePosition[nodeTreePosition.size()];

		if (children[next] == nullptr)
		{
			auto childPosition = nodeTreePosition;
			childPosition.push_back(next);
			auto childBounds = pointcloud::PointCloudUtils::getChildBoundsByIndex(nodeBounds, next);
			children[next] = std::make_unique<OctreeNode>(childPosition, childBounds);
		}

		children[next]->addNode(treePosition, std::move(node));
	}
}

OctreeNode* OctreeNode::getNode(std::vector<uint8_t> treePosition)
{
	if (nodeTreePosition.size() == (treePosition.size() - 1))
	{
		int next = treePosition[nodeTreePosition.size()];
        if (children[next] == nullptr)
			return nullptr;
		return children[next].get();
	}
	else {
		int next = treePosition[nodeTreePosition.size()];
       if (children[next] == nullptr)
			return nullptr;
		return children[next]->getNode(treePosition);
	}
}

Octree::Octree(int splits, repo::lib::RepoBounds bounds, std::vector<uint8_t> rootPos)
{
	root = std::make_unique<OctreeNode>(std::vector<uint8_t>(), bounds);
	treeBounds = bounds;
	treeSplits = splits;
	rootPosition = rootPos;

	// Calculate cell length
	noCells = std::pow(2, splits);
	cellLength = (bounds.max() - bounds.min()).x / noCells;
}

void Octree::project(const repo::core::model::PointData& point)
{
	// Now, convert the XYZ position into a tree position given the number of splits
	auto treePosition = pointcloud::PointCloudUtils::project3DPositionToTreePosition(
		point.position,
		treeBounds,
		treeSplits);

	// Now insert the point into the tree
	root->insert(treePosition, point);
}

void Octree::subsample(
	repo::manipulator::modelconvertor::AbstractPointCloudExport* exporter,
	OctreeNode* node,
	TemporaryPointStore* store)
{
	// Check if the node is a leaf

	if (node->isLeaf())
	{
		// If we have reached the child level, we just return.
		return;
	}

	// If we are no leaf, we ask each of our children to subsample
	for (int i = 0; i < 8; i++)
	{
       if (node->children[i] != nullptr)
			subsample(exporter, node->children[i].get(), store);
	}

	// Then we subsample ourselves
	auto sample = std::make_unique<std::vector<repo::core::model::PointData>>();
	int sampleCellsCount = pow(8, REPO_PC_SUBSAMPLE_SPLITS);
	for (int i = 0; i < 8; i++)
	{
		auto child = node->children[i].get();

		// If there is no child attached to this, continue
		if (child == nullptr)
			continue;

		// Load offloaded points on demand. They are released again once this child
		// is processed, so only one offloaded node is held in memory at a time.
		if (store)
			store->load(child);

		auto reducedPoints = std::make_unique<std::vector<repo::core::model::PointData>>();

		// If the child has less than 100 points, we just take them all
		if (child->points->size() < 100)
		{
			for (auto& point : *(child->points))
			{
				sample->push_back(point);
			}
		}
		else
		{
			// Otherwise, we need to sample the points from the child

			// Create structure to hold the indices of our sorted points
			auto cells = std::vector<std::vector<int>>();
			cells.resize(sampleCellsCount);

			// Now go through points
			auto points = child->points.get();
			int numPoints = points->size();
			auto childBounds = child->nodeBounds;
			for (int e = 0; e < numPoints; e++)
			{
				auto point = (*points)[e];
			
				// Project the point to a cell in a 64x64x64 cube spanning the bounds of the child
				int index = pointcloud::PointCloudUtils::project3DPositionToCellIndex(
					point.position,
					childBounds,
					REPO_PC_SUBSAMPLE_SPLITS);

				cells[index].push_back(e);
			}

			// Now go over cells and extract one point by random.
			// The remaining points go into a different collection
			for (int e = 0; e < sampleCellsCount; e++)
			{
				auto& cell = cells[e];
				if (cell.size() > 0)
				{
					// Pick random index
					int randIndex = rand() % cell.size();
				
					// Go over points in cell and either copy to the sample collection or the reduced collection
					for (int j = 0; j < cell.size(); j++)
					{
						int index = cell[j];
						auto p = (*points)[index];
						if (j == randIndex)
						{
							sample->push_back(p);
						}
						else
						{
							reducedPoints->push_back(p);
						}
					}
				}
			}
		}
		
		// After the points are separated, delete the points the child is currently holding
		// and export the reduced points, if there are any left.
		child->points.reset();
		
		auto exportPos = pointcloud::PointCloudUtils::combineTreePositions(rootPosition, child->nodeTreePosition);



		// If there are points that went back into the child, export them
		if (reducedPoints->size() > 0)
		{
			exporter->addTreeNode(reducedPoints.get(), exportPos);
		}
	}

	// After extracting sample points from all children, assign them to this node.
	// The sample is retained until the final tree pass, so release any excess capacity.
	sample->shrink_to_fit();
	node->points = std::move(sample);

	// Completed samples wait for their parent to be processed. Without offloading,
	// the samples of all pending siblings along the traversal path accumulate in memory.
	if (store)
		store->offload(node);

	// Now that the children are all exported, release the child nodes
	for (int i = 0; i < 8; i++)
	{
		node->children[i].reset();
	}
}

void Octree::subsampleTree(
	repo::manipulator::modelconvertor::AbstractPointCloudExport* exporter,
	TemporaryPointStore* store)
{
	// Post order depth first tree traversal

	subsample(exporter, root.get(), store);

	// If the root itself was offloaded (e.g. a single chunk at the root), restore it
	if (store)
		store->load(root.get());
}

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

void TemporaryPointStore::offload(OctreeNode* node)
{
	static_assert(std::is_trivially_copyable_v<PackedPoint>);

	if (node == nullptr || node->pointsOffloaded)
		return;

	uint64_t count = node->points ? node->points->size() : 0;
	uint64_t numBytes = count * sizeof(PackedPoint);

	std::vector<PackedPoint> packed;
	packed.reserve(count);
	if (count > 0)
	{
		for (auto& p : *(node->points))
		{
			packed.push_back({
				p.position.x, p.position.y, p.position.z,
				p.colour.r, p.colour.g, p.colour.b, p.colour.a });
		}
	}
	node->points.reset();

	// Reserve a region of the file atomically, then write without locking
	node->offloadOffset = writePosition.fetch_add(numBytes);
	if (numBytes > 0)
		file.writeAt(node->offloadOffset, packed.data(), numBytes);

	node->offloadCount = count;
	node->pointsOffloaded = true;
}

void TemporaryPointStore::load(OctreeNode* node)
{
	if (node == nullptr || !node->pointsOffloaded)
		return;

	auto points = std::make_unique<std::vector<repo::core::model::PointData>>();
	uint64_t numBytes = node->offloadCount * sizeof(PackedPoint);

	if (numBytes > 0)
	{
		std::vector<PackedPoint> packed(node->offloadCount);
		file.readAt(node->offloadOffset, packed.data(), numBytes);

		points->reserve(node->offloadCount);
		for (auto& p : packed)
		{
			points->emplace_back(
				repo::lib::RepoVector3D64(p.x, p.y, p.z),
				repo::lib::repo_color4d_t(p.r, p.g, p.b, p.a));
		}
	}

	node->points = std::move(points);
	node->pointsOffloaded = false;
}

void Octree::addNode(std::unique_ptr<OctreeNode> node, std::vector<uint8_t> nodePosition)
{
	if (nodePosition.size() > treeSplits)
		throw repo::lib::RepoException("Attempted to insert node into tree with too few levels.");

	// Update the node with the tree position it will have in the new tree.
	// This is important since the incoming node will be coming from a different tree.
	node->nodeTreePosition = nodePosition;

	if (nodePosition.size() == 0)
		root = std::move(node);
	else
		return root->addNode(nodePosition, std::move(node));
}

OctreeNode* Octree::getNode(std::vector<uint8_t> treePosition)
{
	if (treePosition.size() == 0)
		return getRoot();
	else
		return root->getNode(treePosition);
}
