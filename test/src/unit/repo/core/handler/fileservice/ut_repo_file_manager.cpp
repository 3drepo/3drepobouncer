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

#include <gtest/gtest.h>
#include <gmock/gmock.h>
#include <gtest/gtest-matchers.h>
#include <repo/core/handler/fileservice/repo_file_manager.h>
#include <repo/core/model/repo_model_global.h>
#include <repo/core/model/bson/repo_bson_builder.h>
#include <repo/core/model/bson/repo_node.h>
#include <repo/lib/repo_exception.h>
#include <repo/lib/repo_utils.h>
#include "../../../../repo_test_fileservice_info.h"
#include "../../../../repo_test_mock_database.h"
#include "../../../../repo_test_utils.h"
#include <filesystem>
#include <limits>
#include <stdexcept>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>
#endif

using namespace repo::core::handler::fileservice;
using namespace testing;

namespace {
	class FailingOutputBuffer : public std::streambuf {
	public:
		bool failWrite = false;
		bool failFlush = false;

	protected:
		std::streamsize xsputn(const char*, std::streamsize count) override
		{
			return failWrite ? 0 : count;
		}

		int sync() override
		{
			return failFlush ? -1 : 0;
		}
	};

	class FileHandleTestDatabase : public MockDatabase {
	public:
		MOCK_METHOD(void, upsertDocument, (const std::string&, const std::string&,
			const repo::core::model::RepoBSON&, const bool&), (override));
	};

	template<typename IdType>
	void testLargeFileHandle(const IdType& id)
	{
		constexpr uint64_t largeSize = uint64_t{1} << 32;
		if ((std::numeric_limits<size_t>::max)() <= largeSize)
		{
			GTEST_SKIP() << "Large file references require a 64-bit size_t";
		}

		auto handler = std::make_shared<FileHandleTestDatabase>();
		auto config = repo::lib::RepoConfig::fromFile(getDataPath("config/config.json"));
		const auto fileShare = getDataPath("fileShare");
		config.configureFS(fileShare);
		FileManager manager(config, handler);
		auto handle = manager.requestFileHandle("testFileManager", "fileHandleTests", id, {});
		handle->writeData(std::vector<uint8_t>{1});
		auto path = std::filesystem::path(fileShare) / handle->getLinkName();

#ifdef _WIN32
		// Mark the file sparse before seeking so Windows does not allocate 4 GiB of disk space.
		HANDLE sparseFile = CreateFileW(path.c_str(), GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (sparseFile == INVALID_HANDLE_VALUE)
		{
			GTEST_SKIP() << "Cannot open the test file to enable sparse allocation";
		}
		DWORD bytesReturned = 0;
		const bool sparse = DeviceIoControl(sparseFile, FSCTL_SET_SPARSE, nullptr, 0,
			nullptr, 0, &bytesReturned, nullptr) != 0;
		CloseHandle(sparseFile);
		if (!sparse)
		{
			GTEST_SKIP() << "The test filesystem does not support sparse files";
		}
#endif

		// Extend the stored file without streaming gigabytes; hand-in must use its actual size.
		auto* stream = handle->getFileStream();
		stream->seekp(static_cast<std::streamoff>(largeSize));
		stream->put('\0');
		stream->flush();
		ASSERT_TRUE(*stream);
		const auto expectedSize = largeSize + 1;
		EXPECT_CALL(*handler, upsertDocument(_, _, _, _))
			.WillOnce([&](const std::string&, const std::string&, const repo::core::model::RepoBSON& bson, const bool&)
			{
				EXPECT_EQ(bson.getLongField(REPO_REF_LABEL_SIZE), static_cast<int64_t>(expectedSize));
				repo::core::model::RepoRefT<IdType> ref(bson);
				EXPECT_EQ(ref.getId(), id);
				EXPECT_EQ(ref.getFileSize(), expectedSize);
			});

		EXPECT_TRUE(manager.turnInFileHandleForUpload(std::move(handle)));
		EXPECT_TRUE(std::filesystem::exists(path));
		std::filesystem::remove(path);
	}
}

TEST(FileManager, LargeFileHandleWithStringId)
{
	testLargeFileHandle(std::string("large-file"));
}

TEST(FileManager, LargeFileHandleWithUUIDId)
{
	testLargeFileHandle(repo::lib::RepoUUID::createUUID());
}

TEST(FileManager, FileHandleRejectsOutputFailures)
{
	auto handler = std::make_shared<FileHandleTestDatabase>();
	EXPECT_CALL(*handler, upsertDocument(_, _, _, _)).Times(0);
   auto config = repo::lib::RepoConfig::fromFile(getDataPath("config/config.json"));
	const auto fileShare = getDataPath("fileShare");
	config.configureFS(fileShare);
	FileManager manager(config, handler);
	const std::vector<uint8_t> data = {1, 2, 3};

	enum class Failure { Write, Flush, GzipFinalization };
	for (auto failure : {Failure::Write, Failure::Flush, Failure::GzipFinalization})
	{
		SCOPED_TRACE(static_cast<int>(failure));
		FailingOutputBuffer buffer;
		buffer.failWrite = failure != Failure::Flush;
		buffer.failFlush = failure == Failure::Flush;
		auto id = repo::lib::RepoUUID::createUUID().toString();
		auto encoding = failure == Failure::GzipFinalization ? FileManager::Encoding::Gzip : FileManager::Encoding::None;
		auto handle = manager.requestFileHandle("testFileManager", "fileHandleTests", id, {}, encoding);
		ASSERT_TRUE(handle->isFileOpen());
		handle->writeData(data);
		auto link = handle->getLinkName();
		auto& stream = static_cast<std::ostream&>(*handle->getFileStream());
		auto* originalBuffer = stream.rdbuf(&buffer);

		if (failure != Failure::GzipFinalization)
		{
			if (failure == Failure::Write)
			{
				EXPECT_THROW(handle->writeData(data), repo::lib::RepoException);
			}
			else
			{
				EXPECT_THROW(handle->writeData(data.data(), data.size()), repo::lib::RepoException);
			}
			EXPECT_TRUE(handle->isFileOpen());
			EXPECT_EQ(handle->getSize(), data.size());
			stream.rdbuf(originalBuffer);
		}

		EXPECT_THROW(manager.turnInFileHandleForUpload(std::move(handle)), repo::lib::RepoException);
		EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(fileShare) / link));
	}
}

TEST(FileManager, AbandonedFileHandlesRemoveFiles)
{
	auto handler = std::make_shared<FileHandleTestDatabase>();
	EXPECT_CALL(*handler, upsertDocument(_, _, _, _)).Times(0);
	auto config = repo::lib::RepoConfig::fromFile(getDataPath("config/config.json"));
	const auto fileShare = getDataPath("fileShare");
	config.configureFS(fileShare);
	const std::vector<uint8_t> data = {1, 2, 3};

	// Both normal scope exit and exception unwinding must remove uncommitted files.
	for (auto encoding : {FileManager::Encoding::None, FileManager::Encoding::Gzip})
	{
		std::filesystem::path path;
		{
			FileManager manager(config, handler);
			auto handle = manager.requestFileHandle("testFileManager", "fileHandleTests", std::string("abandoned"), {}, encoding);
			handle->writeData(data);
			path = std::filesystem::path(fileShare) / handle->getLinkName();
			ASSERT_TRUE(std::filesystem::exists(path));
		}
		EXPECT_FALSE(std::filesystem::exists(path));

		try
		{
			FileManager manager(config, handler);
			auto handle = manager.requestFileHandle("testFileManager", "fileHandleTests", std::string("unwound"), {}, encoding);
			handle->writeData(data);
			path = std::filesystem::path(fileShare) / handle->getLinkName();
			throw std::runtime_error("abandon upload");
		}
		catch (const std::runtime_error&) {}
		EXPECT_FALSE(std::filesystem::exists(path));
	}

	// A handle must still be able to clean up after its manager is destroyed.
	std::unique_ptr<FileHandle<std::string>> handle;
	{
		FileManager manager(config, handler);
		handle = manager.requestFileHandle("testFileManager", "fileHandleTests", std::string("outlivesManager"), {});
		handle->writeData(data);
	}
	auto path = std::filesystem::path(fileShare) / handle->getLinkName();
	ASSERT_TRUE(std::filesystem::exists(path));
	handle.reset();
	EXPECT_FALSE(std::filesystem::exists(path));
}

TEST(FileManager, FileHandleCleanupDependsOnHandInResult)
{
	auto handler = std::make_shared<FileHandleTestDatabase>();
	auto config = repo::lib::RepoConfig::fromFile(getDataPath("config/config.json"));
	const auto fileShare = getDataPath("fileShare");
	config.configureFS(fileShare);
	FileManager manager(config, handler);
	const std::vector<uint8_t> data = {1, 2, 3};

	// A reported failure or exception removes the file; a successful upsert preserves it.
	EXPECT_CALL(*handler, upsertDocument(_, _, _, _))
		.WillOnce(Throw(repo::lib::RepoException("upsert failed")))
		.WillOnce(Throw(std::runtime_error("upsert threw")))
		.WillOnce(Return());

	for (int attempt = 0; attempt < 3; ++attempt)
	{
		auto handle = manager.requestFileHandle("testFileManager", "fileHandleTests", std::string("handIn"), {});
		handle->writeData(data);
		auto path = std::filesystem::path(fileShare) / handle->getLinkName();
		ASSERT_TRUE(std::filesystem::exists(path));
		if (attempt == 0)
		{
			EXPECT_FALSE(manager.turnInFileHandleForUpload(std::move(handle)));
		}
		else if (attempt == 1)
		{
			EXPECT_THROW(manager.turnInFileHandleForUpload(std::move(handle)), std::runtime_error);
		}
		else
		{
			EXPECT_TRUE(manager.turnInFileHandleForUpload(std::move(handle)));
		}
		EXPECT_EQ(std::filesystem::exists(path), attempt == 2);
		if (attempt == 2)
		{
			std::filesystem::remove(path);
		}
	}

	auto emptyHandle = manager.requestFileHandle("testFileManager", "fileHandleTests", std::string("empty"), {}, FileManager::Encoding::Gzip);
	auto emptyPath = std::filesystem::path(fileShare) / emptyHandle->getLinkName();
	ASSERT_TRUE(std::filesystem::exists(emptyPath));
	EXPECT_FALSE(manager.turnInFileHandleForUpload(std::move(emptyHandle)));
	EXPECT_FALSE(std::filesystem::exists(emptyPath));

	auto closedHandle = manager.requestFileHandle("testFileManager", "fileHandleTests", std::string("closed"), {});
	closedHandle->writeData(data);
	auto closedPath = std::filesystem::path(fileShare) / closedHandle->getLinkName();
	closedHandle->getFileStream()->close();
	EXPECT_THROW(manager.turnInFileHandleForUpload(std::move(closedHandle)), repo::lib::RepoException);
	EXPECT_FALSE(std::filesystem::exists(closedPath));
}

TEST(FileManager, InstantiateManager)
{
	auto empty = std::weak_ptr<repo::core::handler::AbstractDatabaseHandler>();

	// FileManager must be initialised with the fs config
	EXPECT_THROW({
		new FileManager(repo::lib::RepoConfig::fromFile(getDataPath("config/withS3.json")), empty);
	},
	repo::lib::RepoException);
}

TEST(FileManager, UploadFileAndCommitStringId)
{
	// Test if we can upload a file and retrieve it with getRefNode
	// and getFileRef.
	// We should be able to do this when the filename is both a string
	// and a UUID. This test tests the string version.

	auto handler = getHandler();
	auto manager = handler->getFileManager();
	auto db = "testFileManager";
	std::string col = "fileUpload";

	std::string content = "Test File Contents 1";
	std::vector<uint8_t> expected(content.begin(), content.end());
	expected.resize(1024);

	auto id = repo::lib::RepoUUID().createUUID().toString();
	EXPECT_TRUE(manager->uploadFileAndCommit(db, col, id, expected));

	auto ref = manager->getFileRef(db, col, id);
	EXPECT_FALSE(ref.getRefLink().empty());

	auto actual = manager->getFile(db, col, id);
	EXPECT_EQ(expected, actual);
}

TEST(FileManager, UploadFileAndCommitUUIDId)
{
	// Test if we can upload a file and retrieve it with getRefNode
	// and getFileRef.
	// We should be able to do this when the filename is both a string
	// and a UUID. This test tests the UUID version.

	auto handler = getHandler();
	auto manager = handler->getFileManager();
	ASSERT_TRUE(manager);
	auto db = "testFileManager";
	std::string col = "fileUpload";

	std::string content = "Test File Contents 2";
	std::vector<uint8_t> expected(content.begin(), content.end());
	expected.resize(1024);

	auto id = repo::lib::RepoUUID().createUUID();
	EXPECT_TRUE(manager->uploadFileAndCommit(db, col, id, expected));

	auto ref = manager->getFileRef(db, col, id);
	EXPECT_FALSE(ref.getRefLink().empty());

	auto actual = manager->getFile(db, col, id);
	EXPECT_EQ(expected, actual);
}

TEST(FileManager, deleteFileAndRef)
{
	auto handler = getHandler();
	auto manager = handler->getFileManager();

	ASSERT_TRUE(manager);
	auto db = "testFileManager";
	std::string col = "testFileUpload";
	auto fileName = "testFileToRemove";
	auto dataPathName = getDataPath("fileShare/dir1/dir2/dir3/someFile");
	ASSERT_TRUE(repo::lib::doesFileExist(dataPathName));

	EXPECT_TRUE(manager->deleteFileAndRef(db, col, {fileName}));

	auto res = handler->findOneByUniqueID(db, col + "." + REPO_COLLECTION_EXT_REF, fileName);
	EXPECT_TRUE(res.isEmpty());

	EXPECT_FALSE(repo::lib::doesFileExist(dataPathName));

	// Deleting a file a second time should not do anything, but not throw either
	EXPECT_FALSE(manager->deleteFileAndRef(db, col, {fileName}));
}

TEST(FileManager, GetExtFsPath)
{
	using namespace repo::core::model;
	using namespace testing;

	auto handler = getHandler();

	std::string refId = repo::lib::RepoUUID().createUUID().toString();
	std::string teamspace = "FileManagerTest";
	std::string collection = testing::getRandomContainer();
	std::string extFilePath = "FileManager/external_file.txt";
	std::string extFileName = "external_file.txt";

	// Build an EXTFS node explicitly, as serialising an EXTFS node is not allowed

	{
		RepoBSONBuilder builder;
		builder.append(REPO_LABEL_ID, refId);
		builder.append(REPO_REF_LABEL_TYPE, RepoRef::REPO_REF_TYPE_EXTFS);
		builder.append(REPO_REF_LABEL_LINK, extFilePath);
		builder.append(REPO_REF_LABEL_NAME, extFileName);
		builder.append(REPO_REF_LABEL_SIZE, (int64_t)19);

		handler->insertDocument(
			teamspace,
			collection + "." + REPO_COLLECTION_EXT_REF,
			builder.obj()
		);
	}

	auto ref = handler->getFileManager()->getFileRef(teamspace, collection, refId);
	EXPECT_THAT(ref.getType(), Eq(RepoRef::RefType::EXTFS));

	{
		// This config file does not have an extfs path configured.

		auto config = repo::lib::RepoConfig::fromFile(getDataPath("config/configNoExtFs.json"));

		// Even though fs is not used in this test, a valid config must be provided
		// otherwise fs handler will throw.

		config.configureFS(getDataPath("fileShare"));

		// Extfs is optional, as not all bouncer operations (e.g. clash) require access
		// to it. When it is accessed though, FileManager should assert that it is
		// configured.

		handler->setFileManager(std::make_shared<repo::core::handler::fileservice::FileManager>(config, handler));

		EXPECT_THROW(handler->getFileManager()->getFilePath(ref), repo::lib::RepoException);
	}

	{
		auto config = repo::lib::RepoConfig::fromFile(getDataPath("config/config.json"));
		config.configureFS(getDataPath("fileShare"));
		config.configureExtFS(getDataPath(""));
		handler->setFileManager(std::make_shared<repo::core::handler::fileservice::FileManager>(config, handler));

		auto mountPoint = std::filesystem::path(getDataPath(""));
		auto expectedPath = mountPoint / extFilePath;

		EXPECT_THAT(handler->getFileManager()->getFilePath(ref), Eq(expectedPath.string()));
	}
}

TEST(FileManager, FileHandle)
{
	auto handler = getHandler();
	auto manager = handler->getFileManager();

	ASSERT_TRUE(manager);
	auto db = "testFileManager";
	std::string col = "fileHandleTests";

	std::string content1 = "File Handle Test";
	std::string content2 = " File Contents";

	std::vector<uint8_t> expected1(content1.begin(), content1.end());
	std::vector<uint8_t> expected2(content2.begin(), content2.end());

	std::vector<uint8_t> expected(expected1.begin(), expected1.end());
	expected.insert(expected.end(), expected2.begin(), expected2.end());


	// Test 1: Get file handle, write to it twice, turn it in, then check.
	// No encoding
	{
		auto id = repo::lib::RepoUUID().createUUID();
		auto handle = manager->requestFileHandle(
			db,
			col,
			id,
			{}
		);

		EXPECT_THAT(handle, Ne(nullptr));

		// Write data first time
		handle->writeData(expected1);

		// Write data second time
		handle->writeData(expected2.data(), expected2.size());

		// Turn in the handle
		bool success = manager->turnInFileHandleForUpload(std::move(handle));
		EXPECT_THAT(success, Eq(true));
		EXPECT_THAT(handle, Eq(nullptr));

		// Check Ref
		auto ref = manager->getFileRef(db, col, id);
		EXPECT_FALSE(ref.getRefLink().empty());
		EXPECT_EQ(ref.getFileSize(), expected.size());

		// Check content
		auto actual = manager->getFile(db, col, id);
		EXPECT_EQ(expected, actual);
	}

	// Test 2: Get file handle, write to it twice, turn it in, then check.
	// Gzip Encoding
	{
		auto id = repo::lib::RepoUUID().createUUID();
		auto handle = manager->requestFileHandle(
			db,
			col,
			id,
			{},
			repo::core::handler::fileservice::FileManager::Encoding::Gzip
		);

		EXPECT_THAT(handle, Ne(nullptr));

		// Write data first time
		handle->writeData(expected1);

		// Write data second time
		handle->writeData(expected2.data(), expected2.size());

		// Turn in the handle
		bool success = manager->turnInFileHandleForUpload(std::move(handle));
		EXPECT_THAT(success, Eq(true));
		EXPECT_THAT(handle, Eq(nullptr));

		// Check Ref
		auto ref = manager->getFileRef(db, col, id);
		EXPECT_FALSE(ref.getRefLink().empty());
		const auto storedSize = std::filesystem::file_size(manager->getFilePath(ref));
		EXPECT_NE(storedSize, expected.size());
		EXPECT_EQ(ref.getFileSize(), storedSize);

		// Check content
		auto actual = manager->getFile(db, col, id, repo::core::handler::fileservice::FileManager::Encoding::Gzip);
		EXPECT_EQ(expected, actual);
	}

	// Test 3: Try turning in file handle without ever writing to it.
	{
		auto id = repo::lib::RepoUUID().createUUID();
		auto handle = manager->requestFileHandle(
			db,
			col,
			id,
			{},
			repo::core::handler::fileservice::FileManager::Encoding::Gzip
		);

		EXPECT_THAT(handle, Ne(nullptr));

		auto linkName = handle->getLinkName();

		// Turn in the handle
		bool success = manager->turnInFileHandleForUpload(std::move(handle));
		EXPECT_THAT(success, Ne(true));
		EXPECT_THAT(handle, Eq(nullptr));

		auto fullPath = getDataPath("fileShare") + "/" + linkName;
		EXPECT_FALSE(repo::lib::doesFileExist(fullPath));
	}

	// Test 4: File stream goes away while writing
	{
		auto id = repo::lib::RepoUUID().createUUID();
		auto handle = manager->requestFileHandle(
			db,
			col,
			id,
			{},
			repo::core::handler::fileservice::FileManager::Encoding::Gzip
		);

		EXPECT_THAT(handle, Ne(nullptr));

		// Write data first time
		handle->writeData(expected1);

		// Close file stream
		auto fileStream = handle->getFileStream();
		fileStream->close();

		// Attempt to write data a second time
		EXPECT_THROW(handle->writeData(expected2), repo::lib::RepoException);

		// Attempt to turn in the handle for upload
		EXPECT_THROW(manager->turnInFileHandleForUpload(std::move(handle)), repo::lib::RepoException);
	}

	// Test 5: Operate multiple file handles at the same time
	{
		auto id1 = repo::lib::RepoUUID().createUUID();
		auto handle1 = manager->requestFileHandle(
			db,
			col,
			id1,
			{},
			repo::core::handler::fileservice::FileManager::Encoding::Gzip
		);

		auto id2 = repo::lib::RepoUUID().createUUID();
		auto handle2 = manager->requestFileHandle(
			db,
			col,
			id2,
			{}
		);

		EXPECT_THAT(handle1, Ne(nullptr));
		EXPECT_THAT(handle2, Ne(nullptr));

		// Write data to first handle
		handle1->writeData(expected1);

		// Write data to second handle
		handle2->writeData(expected2);

		// Turn in first handle and check data
		{
			bool success = manager->turnInFileHandleForUpload(std::move(handle1));
			EXPECT_THAT(success, Eq(true));
			EXPECT_THAT(handle1, Eq(nullptr));

			// Check Ref
			auto ref = manager->getFileRef(db, col, id1);
			EXPECT_FALSE(ref.getRefLink().empty());

			// Check content
			auto actual = manager->getFile(db, col, id1, repo::core::handler::fileservice::FileManager::Encoding::Gzip);
			EXPECT_EQ(expected1, actual);
		}

		// Turn in second handle and check data
		{
			bool success = manager->turnInFileHandleForUpload(std::move(handle2));
			EXPECT_THAT(success, Eq(true));
			EXPECT_THAT(handle2, Eq(nullptr));

			// Check Ref
			auto ref = manager->getFileRef(db, col, id2);
			EXPECT_FALSE(ref.getRefLink().empty());

			// Check content
			auto actual = manager->getFile(db, col, id2);
			EXPECT_EQ(expected2, actual);
		}
	}
}