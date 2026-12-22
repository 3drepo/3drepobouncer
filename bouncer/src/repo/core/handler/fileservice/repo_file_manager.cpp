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
#include <regex>
#include "repo_file_manager.h"
#include "repo/core/handler/database/repo_query.h"
#include "repo/core/handler/repo_database_handler_abstract.h"
#include "repo/lib/repo_exception.h"
#include "repo/core/model/repo_model_global.h"
#include "repo/core/model/bson/repo_bson.h"
#include "repo/core/model/bson/repo_bson_factory.h"
#include "repo/core/model/bson/repo_bson_builder.h"
#include "repo_file_handler_fs.h"
#include <boost/iostreams/concepts.hpp>
#include <boost/iostreams/filtering_stream.hpp>
#include <boost/iostreams/filter/gzip.hpp>
#include <boost/iostreams/copy.hpp>
#include <boost/interprocess/streams/bufferstream.hpp>
#include <filesystem>
#include <istream>
#include <limits>
#include <unordered_set>

using namespace repo::core::handler::fileservice;

namespace {
	// Small adapter because Boost's filter chein expects a sink object, not just a write function.
	// Use ofstream::write so failed writes, including during gzip finalization,
	// set the file stream's error state instead of bypassing it via the stream buffer.
	class CheckedFileSink : public boost::iostreams::sink {
	public:
		explicit CheckedFileSink(std::ofstream& stream) : stream(stream) {}

		std::streamsize write(const char* data, std::streamsize size)
		{
			if (!stream.write(data, size))
			{
				throw repo::lib::RepoException("Failed to write to upload file stream");
			}
			return size;
		}

	private:
		std::ofstream& stream;
	};
}

FileManager::FileManager(
	const repo::lib::RepoConfig& config,
	std::weak_ptr<AbstractDatabaseHandler> handler)
	:dbHandler(handler)
{
	auto fsConfig = config.getFSConfig();
	if (fsConfig.configured) {
		fsHandler = std::make_shared<FSFileHandler>(fsConfig.dir, fsConfig.nLevel);
	}
	else {
		throw repo::lib::RepoException("Filestore configuration must be provided.");
	}
	auto extFs = config.getExtFSConfig();
	if (extFs.configured) {
		extfsMountDirectory = extFs.dir;
	}
}

std::shared_ptr<repo::core::handler::AbstractDatabaseHandler> FileManager::getDbHandler()
{
	return dbHandler.lock();
}

template<typename IdType>
bool FileManager::uploadFileAndCommit(
	const std::string                            &databaseName,
	const std::string                            &collectionNamePrefix,
	const IdType                                 &id,
	const std::vector<uint8_t>                   &bin,
	const Metadata                               &metadata,
	const Encoding                               &encoding)
{
	bool success = true;
	auto fileUUID = repo::lib::RepoUUID::createUUID();

	// Create local references that can be reassigned, if we need to do any
	// further processing...

	const std::vector<uint8_t>* fileContents = &bin;
	auto fileMetadata = metadata;

	switch (encoding)
	{
		case Encoding::Gzip:
		{
			// Use stringstream as a binary container to hold the compressed data
			std::ostringstream compressedstream;

			// Bufferstream operates directly over the user provided array
			boost::interprocess::bufferstream uncompressed((char*)bin.data(), bin.size());

			// In stream form for filtering_istream
			std::istream uncompressedStream(uncompressed.rdbuf());

			boost::iostreams::filtering_istream in;
			in.push(boost::iostreams::gzip_compressor());
			in.push(uncompressedStream); // For some reason bufferstream is ambigous between stream and streambuf, so wrap it unambiguously

			boost::iostreams::copy(in, compressedstream);

			auto compresseddata = compressedstream.str();
			fileContents = new std::vector<uint8_t>(compresseddata.begin(), compresseddata.end());

			fileMetadata["encoding"] = std::string("gzip");
		}
		break;
	}

	std::string linkName;
	try {
		linkName = fsHandler->uploadFile(databaseName, collectionNamePrefix, fileUUID.toString(), *fileContents);
	}
	catch (const std::exception& e)
	{
		if (fileContents != &bin)
		{
			delete fileContents;
		}
		std::throw_with_nested(repo::lib::RepoFileUploadException("Failed to upload " + fileUUID.toString()));
	}

	if (success = !linkName.empty()) {
		success = upsertFileRef(
			databaseName,
			collectionNamePrefix,
			id,
			linkName,
			fsHandler->getType(),
			fileContents->size(),
			fileMetadata);
	}

	// If we've created a new vector, clean it up. metadata doesn't need to be
	// deleted because Mongo BSONs have built in smart-pointers allowing them to
	// be passed by value.

	if (fileContents != &bin)
	{
		delete fileContents;
	}

	return success;
}

bool FileManager::deleteFileAndRef(
	const std::string& databaseName,
	const std::string& collectionNamePrefix,
	const std::set<std::string>& names
)
{
	using namespace repo::core::handler::database::query;

	if (names.empty()) {
		return true;
	}

	auto handler = getDbHandler();

	auto cursor = handler->findCursorByCriteria(
		databaseName,
		collectionNamePrefix + "." + REPO_COLLECTION_EXT_REF,
		Eq(REPO_LABEL_ID, names)
	);

	std::unordered_set<std::string> fsHandlerLinkNames;
	for (auto& ref : *cursor) {
		repo::core::model::RepoRefT<std::string> node(ref); // The argument is a string, so we are only considering this type of ref node.
		switch (node.getType()) {
		case repo::core::model::RepoRef::RefType::FS:
			fsHandlerLinkNames.insert(node.getRefLink());
			break;
		}
	}

	bool success = fsHandlerLinkNames.size();

	for (auto& name : fsHandlerLinkNames) {
		success &= fsHandler->deleteFile(databaseName, collectionNamePrefix, name);
	}

	handler->dropDocuments(
		databaseName,
		collectionNamePrefix + "." + REPO_COLLECTION_EXT_REF,
		Eq(REPO_LABEL_ID, names)
	);

	return success;
}

repo::core::model::RepoRefT<std::string> FileManager::getFileRef(
	const std::string                            &databaseName,
	const std::string                            &collectionNamePrefix,
	const std::string                            &fileName) {

	auto doc = getDbHandler()->findOneByUniqueID(
		databaseName,
		collectionNamePrefix + "." + REPO_COLLECTION_EXT_REF,
		fileName
	);

	// During multi-threaded operations with insertMany, it is possible that a db entry is created
	// before the file is committed and a ref is added to the ref table.
	if (doc.isEmpty())
		throw repo::lib::RepoRefMissingException("Ref entry for file " + fileName + " unavailable");

	auto ref = repo::core::model::RepoRefT<std::string>(doc);

	return ref;
}

repo::core::model::RepoRefT<repo::lib::RepoUUID> FileManager::getFileRef(
	const std::string& databaseName,
	const std::string& collectionNamePrefix,
	const repo::lib::RepoUUID& id) {
	return repo::core::model::RepoRefT<repo::lib::RepoUUID>(
		getDbHandler()->findOneByUniqueID(
			databaseName,
			collectionNamePrefix + "." + REPO_COLLECTION_EXT_REF,
			id
		)
	);
}

template<typename IdType>
std::vector<uint8_t> FileManager::getFile(
	const std::string& databaseName,
	const std::string& collectionNamePrefix,
	const IdType& fileName
) {
	return getFile(databaseName, collectionNamePrefix, fileName, Encoding::None);
}

template<typename IdType>
std::vector<uint8_t> FileManager::getFile(
	const std::string                            &databaseName,
	const std::string                            &collectionNamePrefix,
	const IdType                                 &fileName,
	const Encoding								 &encoding
) {
	std::vector<uint8_t> file;
	auto ref = getFileRef(databaseName, collectionNamePrefix, fileName);
	const auto keyName = ref.getRefLink();
	const auto type = ref.getType(); //Should return enum

	switch (type) {
	case repo::core::model::RepoRef::RefType::FS:
	{
		repoTrace << "Getting file (" << keyName << ") from FS";
		file = fsHandler->getFile(databaseName, collectionNamePrefix, keyName);

		switch (encoding) {
		case Encoding::Gzip:
			// Use stringstream as a binary container to hold the uncompressed data
			std::ostringstream uncompressedstream;

			// Bufferstream operates directly over the user provided array
			boost::interprocess::bufferstream compressed((char*)file.data(), file.size());

			// In stream form for filtering_istream
			std::istream compressedStream(compressed.rdbuf());

			boost::iostreams::filtering_istream in;
			in.push(boost::iostreams::gzip_decompressor());
			in.push(compressedStream); // For some reason bufferstream is ambigous between stream and streambuf, so wrap it unambiguously

			boost::iostreams::copy(in, uncompressedstream);

			auto uncompresseddata = uncompressedstream.str();
			file = std::vector<uint8_t>(uncompresseddata.begin(), uncompresseddata.end());
		}
	}
	break;
	default:
		repoError << "Trying to read a file from " << repo::core::model::RepoRef::convertTypeAsString(type) << " but connection to this service is not configured.";
	}

	return file;
}

// Explicit instantations for the two id types supported

template std::vector<uint8_t> FileManager::getFile(const std::string&, const std::string&, const std::string&);
template std::vector<uint8_t> FileManager::getFile(const std::string&, const std::string&, const repo::lib::RepoUUID&);
template std::vector<uint8_t> FileManager::getFile(const std::string&, const std::string&, const std::string&, const Encoding&);
template std::vector<uint8_t> FileManager::getFile(const std::string&, const std::string&, const repo::lib::RepoUUID&, const Encoding&);

/**
 * Get the file base on the the ref entry in database
 */
std::ifstream FileManager::getFileStream(
	const std::string                            &databaseName,
	const std::string                            &collectionNamePrefix,
	const std::string                            &fileName
) {
	std::ifstream fs;
	auto ref = getFileRef(databaseName, collectionNamePrefix, fileName);
	const auto keyName = ref.getRefLink();
	const auto type = ref.getType(); //Should return enum

	switch (type) {
	case repo::core::model::RepoRef::RefType::FS:
	{
		repoTrace << "Getting file (" << keyName << ") from FS";
		fs = fsHandler->getFileStream(databaseName, collectionNamePrefix, keyName);
	}
	break;
	default:
		repoError << "Trying to read a file from " << repo::core::model::RepoRef::convertTypeAsString(type) << " but connection to this service is not configured.";
	}

	return fs;
}

std::string FileManager::getFilePath(
	const repo::core::model::RepoRef& ref
)
{
	switch (ref.getType())
	{
	case repo::core::model::RepoRef::RefType::FS:
		return fsHandler->getFilePath(ref.getRefLink());
	case repo::core::model::RepoRef::RefType::EXTFS:
		if (extfsMountDirectory.empty()) {
			throw repo::lib::RepoInvalidConfigException("External fs mount directory not configured.");
		}
		return (extfsMountDirectory / ref.getRefLink()).string();
	}
	throw repo::lib::RepoException("Unsupported RepoRef type: " + repo::core::model::RepoRef::convertTypeAsString(ref.getType()));
}

template<typename IdType>
std::unique_ptr<FileHandle<IdType>> FileManager::requestFileHandle(
	const std::string& databaseName,
	const std::string& collectionNamePrefix,
	const IdType& id,
	Metadata metadata,
	const Encoding& encoding)
{
	// Create file ID that doubles as file name
	auto fileUUID = repo::lib::RepoUUID::createUUID();

	// Create optional filter for gzip compression
	auto outStream = std::make_unique<boost::iostreams::filtering_stream<boost::iostreams::output>>();
	switch (encoding)
	{
		case FileManager::Encoding::Gzip:
		{
			outStream->push(boost::iostreams::gzip_compressor());
			metadata["encoding"] = std::string("gzip");
		}
		break;
	}

	std::string linkName;
	std::unique_ptr<FileHandle<IdType>> handle;
	try
	{
		auto fileStream = fsHandler->uploadFileStream(databaseName, collectionNamePrefix, fileUUID.toString(), linkName);
		handle = std::make_unique<FileHandle<IdType>>(
			databaseName,
			collectionNamePrefix,
			fileUUID,
			linkName,
			id,
			metadata,
			fsHandler,
			std::move(fileStream),
			std::move(outStream)
		);
	}
	catch (...)
	{
	  // No handle owns the file yet, so clean up if setup or construction failed.
		if (!linkName.empty())
		{
			try { fsHandler->deleteFile(databaseName, collectionNamePrefix, linkName); }
			catch (...) {}
		}
		throw;
	}

   // From here, the handle also cleans up if attaching the sink throws.
	handle->outStream->push(CheckedFileSink(*handle->fileStream), 0);
	return handle;
}

template<typename IdType>
bool FileManager::turnInFileHandleForUpload(std::unique_ptr<FileHandle<IdType>> fileHandle)
{
	if (!fileHandle->isFileOpen())
	{
	  throw repo::lib::RepoException("FileManager::turnInFileHandleForUpload: File was already closed");
	}

	fileHandle->closeStreams();

	// Upsert the document
	auto linkName = fileHandle->getLinkName();
	bool success = false;
	if (!linkName.empty())
	{
		auto db = fileHandle->getDatabaseName();
		auto col = fileHandle->getCollectionNamePrefix();

		if (fileHandle->getSize() > 0)
		{
			// Need to get the actual size here because with gzip, it might be different.
			const auto storedSize = std::filesystem::file_size(fsHandler->getFilePath(linkName));
			// RepoRef uses size_t in memory and a signed 64-bit BSON size on disk.
			if (storedSize > (std::numeric_limits<size_t>::max)() ||
				storedSize > (std::numeric_limits<int64_t>::max)())
			{
				throw repo::lib::RepoException("Stored file is too large for a file reference: " + linkName);
			}
			success = upsertFileRef(
				db,
				col,
				fileHandle->getId(),
				linkName,
				fsHandler->getType(),
				static_cast<size_t>(storedSize),
				fileHandle->getMetadata()
			);
		}
		else
		{
			repoWarning << "Valid file handle closed, but no data was written to it.";
		}
	}

 if (success)
	{
		// Keep the file only after its database reference has been written.
		fileHandle->markCommitted();
	}
	return success;
}

bool FileManager::dropFileRef(
	const repo::core::model::RepoBSON            bson,
	const std::string                            &databaseName,
	const std::string                            &collectionNamePrefix)
{
	std::string collectionName = collectionNamePrefix + "." + REPO_COLLECTION_EXT_REF;

	try {
		getDbHandler()->dropDocument(bson, databaseName, collectionName);
	}
	catch (const repo::lib::RepoException& e)
	{
		repoError << e.printFull();
		return false;
	}

	repoInfo << "File ref for " << collectionName << " dropped.";
	return true;
}

repo::core::model::RepoRefT<std::string> FileManager::makeRefNode(
	const std::string& id,
	const std::string& link,
	const repo::core::model::RepoRef::RefType& type,
	const size_t& size,
	const repo::core::model::RepoRef::Metadata& metadata)
{
	return repo::core::model::RepoBSONFactory::makeRepoRef(id, type, link, size, metadata);
}

repo::core::model::RepoRefT<repo::lib::RepoUUID> FileManager::makeRefNode(
	const repo::lib::RepoUUID& id,
	const std::string& link,
	const repo::core::model::RepoRef::RefType& type,
	const size_t& size,
	const repo::core::model::RepoRef::Metadata& metadata)
{
	return repo::core::model::RepoBSONFactory::makeRepoRef(id, type, link, size, metadata);
}

template<typename IdType>
bool FileManager::upsertFileRef(
	const std::string                            &databaseName,
	const std::string                            &collectionNamePrefix,
	const IdType                                 &id,
	const std::string                            &link,
	const repo::core::model::RepoRef::RefType    &type,
	const size_t                                 &size,
	const repo::core::model::RepoRef::Metadata   &metadata)
{
	try
	{
		auto refObj = makeRefNode(id, link, type, size, metadata);
		std::string collectionName = collectionNamePrefix + "." + REPO_COLLECTION_EXT_REF;
		getDbHandler()->upsertDocument(databaseName, collectionName, refObj, true);
	}
	catch (const repo::lib::RepoException& e)
	{
		repoError << e.printFull(); // Let the explicit error handling take over from here
		return false;
	}
	return true;
}

// Explicit instantations for the two possible fileName types

template bool FileManager::uploadFileAndCommit<std::string>(
	const std::string&,
	const std::string&,
	const std::string&,
	const std::vector<uint8_t>&,
	const Metadata&,
	const Encoding&);

template bool FileManager::uploadFileAndCommit<repo::lib::RepoUUID>(
	const std::string&,
	const std::string&,
	const repo::lib::RepoUUID&,
	const std::vector<uint8_t>&,
	const Metadata&,
	const Encoding&);

template std::unique_ptr<FileHandle<std::string>> FileManager::requestFileHandle<std::string>(
	const std::string&,
	const std::string&,
	const std::string&,
	Metadata,
	const Encoding&);

template std::unique_ptr<FileHandle<repo::lib::RepoUUID>> FileManager::requestFileHandle<repo::lib::RepoUUID>(
	const std::string&,
	const std::string&,
	const repo::lib::RepoUUID&,
	Metadata,
	const Encoding&);

template bool FileManager::turnInFileHandleForUpload(
	std::unique_ptr<FileHandle<std::string>>);

template bool FileManager::turnInFileHandleForUpload(
	std::unique_ptr<FileHandle<repo::lib::RepoUUID>>);