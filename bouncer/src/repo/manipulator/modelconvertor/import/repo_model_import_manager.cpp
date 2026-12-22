/**
*  Copyright (C) 2019 3D Repo Ltd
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

#include "repo_model_import_manager.h"
#include "repo/lib/repo_utils.h"
#include "repo/error_codes.h"
#include "repo_model_import_assimp.h"
#include "repo_model_import_ifc.h"
#include "repo_model_import_3drepo.h"
#include "repo_model_import_oda.h"
#include "repo_model_import_synchro.h"
#include "repo_model_import_xyz.h"
#include "repo/lib/repo_units.h"
#include <repo/core/handler/repo_database_handler_abstract.h>
#include <repo/core/handler/database/repo_query.h>
#include <repo/core/model/bson/repo_bson.h>
#include <repo/core/model/bson/repo_node.h>
#include <filesystem>

using namespace repo::manipulator::modelconvertor;
using namespace repo::lib;

repo::core::model::RepoScene* ModelImportManager::ImportFromFile(
	const repo::manipulator::modelconvertor::ModelImportConfig& config,
	std::shared_ptr<repo::core::handler::AbstractDatabaseHandler> handler
) const 
{
	auto revision = fetchRevision(handler, 
		config.getDatabaseName(),
		config.getProjectName(),
		config.getRevisionId()
	);
	
	if (!revision.getOrgFiles().size()) {
		throw repo::lib::RepoImportException(REPOERR_FILE_REF_MISSING);
	}

	auto refId = revision.getOrgFiles()[0];

	auto fileManager = handler->getFileManager();

	auto refNode = fileManager->getFileRef(
		config.getDatabaseName(),
		config.getProjectName() + "." + REPO_COLLECTION_HISTORY,
		refId
	);
	auto name = refNode.getFileName();
	auto file = fileManager->getFilePath(refNode);

	if (!repo::lib::doesFileExist(std::filesystem::u8path(file))) {
		throw repo::lib::RepoImportException(REPOERR_MODEL_FILE_READ);
	}

	auto modelConvertor = chooseModelConvertor(name, config);
	if (!modelConvertor) {
		throw repo::lib::RepoImporterUnavailable(name, REPOERR_FILE_TYPE_NOT_SUPPORTED);
	}

	cleanUpExistingImport(
		config.getDatabaseName(),
		config.getProjectName(),
		config.getRevisionId(),
		handler
	);

	repoTrace << "Importing model and generating Repo Scene";

	uint8_t err;
	repo::core::model::RepoScene* scene = modelConvertor->importModel(file, name, handler, err);
	
	// Not all model converters follow the new exception based error handling, so
	// make sure any error codes are propagated from here up.
	if (!scene) {
		throw repo::lib::RepoSceneProcessingException("Model converter failed", err);
	}

	if (!scene->isRevisioned()) {
		scene->setRevision(
			config.getDatabaseName(),
			config.getProjectName(),
			config.getRevisionId()
		);
	}

	if (!scene->hasRoot()) {
		scene->loadRootNode(handler.get());
	}

	auto fileUnits = modelConvertor->getUnits();
	auto targetUnits = config.getTargetUnits();

	auto unitsScale = units::determineScaleFactor(fileUnits, targetUnits);
	repoInfo << "File units: " << units::toUnitsString(fileUnits) << "\tTarget units: " << units::toUnitsString(targetUnits);

    // Importers that convert geometry and offsets themselves must not be scaled again.
    if (unitsScale != 1.0 && !modelConvertor->appliesUnitConversion()) {
		repoInfo << "Applying scaling factor of " << unitsScale << " to convert " << units::toUnitsString(fileUnits) << " to " << units::toUnitsString(targetUnits);
		scene->applyScaleFactor(unitsScale);
	}

	if (modelConvertor->requireReorientation()) {
		repoTrace << "rotating model by 270 degress on the x axis...";
		scene->reorientateDirectXModel();
	}

	// Apply the in-leaf node metadata shim, on the scene directly or the db,
	// depending on whether this was a streamed import or not.
	if (scene) {
		repoInfo << "Connecting metadata within leaf nodes...";
		if (scene->getAllMeshes(repo::core::model::RepoScene::GraphType::DEFAULT).size()) {
			connectMetadataNodes(scene);
		}
		else {
			connectMetadataNodes(scene, handler);
		}
	}

	return scene;
}

std::shared_ptr<AbstractModelImport> ModelImportManager::chooseModelConvertor(
	const std::string &file,
	const repo::manipulator::modelconvertor::ModelImportConfig &config
) const {
	std::string fileExt = repo::lib::getExtension(file);
	repo::lib::toUpper(fileExt);

	std::shared_ptr<AbstractModelImport> modelConvertor = nullptr;

	//NOTE: IFC and ODA checks needs to be done before assimp otherwise assimp will try to import IFC/DXF
	if (fileExt == ".IFC")
		modelConvertor = std::shared_ptr<AbstractModelImport>(new repo::manipulator::modelconvertor::IFCModelImport(config));
	else if (repo::manipulator::modelconvertor::OdaModelImport::isSupportedExts(fileExt))
		modelConvertor = std::shared_ptr<AbstractModelImport>(new repo::manipulator::modelconvertor::OdaModelImport(config));
	else if (repo::manipulator::modelconvertor::AssimpModelImport::isSupportedExts(fileExt))
		modelConvertor = std::shared_ptr<AbstractModelImport>(new repo::manipulator::modelconvertor::AssimpModelImport(config));
	else if (fileExt == ".BIM")
		modelConvertor = std::shared_ptr<AbstractModelImport>(new repo::manipulator::modelconvertor::RepoModelImport(config));
	else if (fileExt == ".SPM")
		modelConvertor = std::shared_ptr<AbstractModelImport>(new repo::manipulator::modelconvertor::SynchroModelImport(config));
	else if (fileExt == ".XYZ")
		modelConvertor = std::shared_ptr<AbstractModelImport>(new repo::manipulator::modelconvertor::XYZModelImport(config));

	return modelConvertor;
}

void ModelImportManager::connectMetadataNodes(repo::core::model::RepoScene* scene) const
{
	for (auto& metadata : scene->getAllMetadata(repo::core::model::RepoScene::GraphType::DEFAULT)) {
		for (auto& parent : scene->getParentNodesFiltered(repo::core::model::RepoScene::GraphType::DEFAULT, metadata, repo::core::model::NodeType::TRANSFORMATION)) {

			if (scene->getChildrenNodesFiltered(repo::core::model::RepoScene::GraphType::DEFAULT,
				parent->getSharedID(),
				repo::core::model::NodeType::TRANSFORMATION).size())
			{
				continue;
			}

			bool isLeafNode = true;

			repo::core::model::RepoNodeSet meshNodes;

			for (auto& mesh : scene->getChildrenNodesFiltered(repo::core::model::RepoScene::GraphType::DEFAULT,
				parent->getSharedID(),
				repo::core::model::NodeType::MESH))
			{
				if (mesh->getName().size()) {
					isLeafNode = false;
					break;
				}

				meshNodes.insert(mesh);
			}

			if (!isLeafNode) {
				continue;
			}

			scene->addInheritance(repo::core::model::RepoScene::GraphType::DEFAULT,
				meshNodes,
				metadata);
		}
	}
}

void repo::manipulator::modelconvertor::ModelImportManager::cleanUpExistingImport(
	const std::string& teamspace,
	const std::string& container,
	const repo::lib::RepoUUID& revisionId,
	std::shared_ptr<repo::core::handler::AbstractDatabaseHandler> handler
) const
{
	using namespace repo::core::handler::database::query;

	auto collection = container + "." + REPO_COLLECTION_SCENE;

	RepoQueryBuilder filter;
	filter.append(Eq(REPO_NODE_REVISION_ID, revisionId));
	filter.append(Exists(REPO_LABEL_BINARY_REFERENCE, true));

	auto docsWithBinaries = handler->findCursorByCriteria(
		teamspace,
		collection,
		filter
	);
	std::set<std::string> refsToDelete;
	for (auto& doc : *docsWithBinaries) {
		refsToDelete.insert(doc.getBinaryReference().getStringField(REPO_LABEL_BINARY_FILENAME));
	}

	handler->getFileManager()->deleteFileAndRef(
		teamspace,
		collection,
		refsToDelete
	);

	handler->dropDocuments(
		teamspace,
		collection,
		Eq(REPO_NODE_REVISION_ID, revisionId)
	);
}

void ModelImportManager::connectMetadataNodes(repo::core::model::RepoScene* scene,
	std::shared_ptr<repo::core::handler::AbstractDatabaseHandler> handler) const
{
	// This is a shim that parents metadata nodes to any hidden meshes of leaf
	// nodes for an already committed scene.

	using namespace repo::core::handler::database;

	query::RepoQueryBuilder filter;
	filter.append(query::Eq(REPO_NODE_REVISION_ID, scene->getRevisionID()));
	filter.append(query::Eq(REPO_NODE_LABEL_TYPE, {
		std::string(REPO_NODE_TYPE_TRANSFORMATION),
		std::string(REPO_NODE_TYPE_MESH),
		std::string(REPO_NODE_TYPE_METADATA)
	}));

	repo::core::handler::database::query::RepoProjectionBuilder projection;
	projection.includeField(REPO_NODE_LABEL_ID);
	projection.includeField(REPO_NODE_LABEL_SHARED_ID);
	projection.includeField(REPO_NODE_LABEL_PARENTS);
	projection.includeField(REPO_NODE_LABEL_TYPE);
	projection.includeField(REPO_NODE_LABEL_NAME);

	struct TransformationNode {
		std::set<repo::lib::RepoUUID> meshSharedIds;
		std::set<repo::lib::RepoUUID> metadataUniqueIds;

		bool isLeafNode;

		TransformationNode()
			:isLeafNode(true)
		{
		}
	};

	// Indexed by shared id, as is used to determine relationships within the db
	std::unordered_map<repo::lib::RepoUUID, TransformationNode, repo::lib::RepoUUIDHasher> nodes;

	auto cursor = handler->findCursorByCriteria(scene->getDatabaseName(), scene->getProjectName() + ".scene", filter, projection);
	for (auto bson : *cursor)
	{
		auto node = repo::core::model::RepoNode(bson);

		auto type = bson.getStringField(REPO_NODE_LABEL_TYPE);
		if (type == REPO_NODE_TYPE_TRANSFORMATION) {
			for (auto& p : node.getParentIDs()) {
				auto& n = nodes[p];
				n.isLeafNode = false; // Nodes that have transformations as children cannot be leaf nodes
			}
		}
		else if (type == REPO_NODE_TYPE_MESH) {
			for (auto& p : node.getParentIDs()) {
				auto& n = nodes[p];
				if (node.getName().size()) {
					n.isLeafNode = false; // Nodes that have named meshes as children cannot be leaf nodes
				}
				else
				{
					n.meshSharedIds.insert(node.getSharedID());
				}
			}
		}
		else if (type == REPO_NODE_TYPE_METADATA) {
			for (auto& p : node.getParentIDs()) {
				auto& n = nodes[p];
				n.metadataUniqueIds.insert(node.getUniqueID());
			}
		}
	}

	// The nodes map now has everything required to work out which metadata
	// nodes need additional parents.

	auto context = handler->getBulkWriteContext(scene->getDatabaseName(), scene->getProjectName() + ".scene");
	for (auto& p : nodes) {
		auto& t = p.second;
		if (t.isLeafNode) {
			for (auto& m : t.metadataUniqueIds) {
				context->updateDocument(query::AddParent(m, t.meshSharedIds));
			}
		}
	}
}

repo::core::model::ModelRevisionNode ModelImportManager::fetchRevision(
	std::shared_ptr<repo::core::handler::AbstractDatabaseHandler> handler,
	const std::string& teamspace,
	const std::string& container,
	const repo::lib::RepoUUID& revisionId
) const
{
	try {
		return repo::core::model::ModelRevisionNode(
			handler->findOneByUniqueID(
				teamspace,
				container + "." + REPO_COLLECTION_HISTORY,
				revisionId
			)
		);
	}
	catch (RepoBSONException& e) {
		std::throw_with_nested(repo::lib::RepoImportException(REPOERR_REVISION_NOT_FOUND));
	}
}