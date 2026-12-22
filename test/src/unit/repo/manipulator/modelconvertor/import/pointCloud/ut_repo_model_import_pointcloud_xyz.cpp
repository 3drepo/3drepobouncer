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

#include <filesystem>
#include <fstream>
#include <sstream>
#include <gtest/gtest.h>
#include <repo/manipulator/modelconvertor/import/repo_model_import_xyz.h>
#include <repo/manipulator/modeloptimizer/repo_optimizer_point_cloud.h>
#include <test/src/unit/repo_test_utils.h>
#include <test/src/unit/repo_test_matchers.h>
#include <test/src/unit/repo_test_point_utils.h>

using namespace repo::manipulator::modelconvertor;
using namespace repo::test::utils::point;
using namespace testing;

// Class inheriting from the XYZ Model import for testing purposes.
// It allows us to call the protected methods the abstract importer
// uses from the outside.
class XYZModelImportTestExtension : public XYZModelImport
{
public:
	XYZModelImportTestExtension(const ModelImportConfig& settings)
		: XYZModelImport(settings)
	{

	}

	~XYZModelImportTestExtension()
	{

	}

	bool getNextPointPublic(repo::core::model::PointData& point)
	{
		return getNextPoint(point);
	}

	void resetReaderPublic()
	{
		resetReader();
	}

	void loadFilePublic(std::string filePath)
	{
		loadFile(filePath);
	}
};

// Raw values of a test point as they appear in a file.
// Colour and intensity values are in the range 0-255.
struct RawPoint
{
	double x, y, z;
	double r, g, b, a;
	double intensity;
};

static const std::vector<RawPoint> TEST_POINTS = {
	{ 0, 0, 0, 0, 0, 0, 0, 0 },
	{ 1.5, -2.25, 3.125, 255, 128, 0, 255, 17 },
	{ -1000.5, 2000.75, -3000.125, 12, 34, 56, 78, 128 },
	{ 123456.789, -0.001, 42, 200, 100, 50, 25, 255 },
	{ -7, 8, -9, 1, 2, 3, 4, 99 },
};

static float toUnit(double v)
{
	return static_cast<float>(v / 255);
}

// Writes an XYZ file with the given contents to the temp directory and
// returns its path.
static std::string writeTempXYZ(const std::string& name, const std::string& contents)
{
	auto path = std::filesystem::temp_directory_path() / ("ut_xyz_" + name + ".xyz");
	std::ofstream out(path, std::ios::out | std::ios::binary | std::ios::trunc);
	EXPECT_TRUE(out.is_open());
	out << contents;
	out.close();
	return path.string();
}

// Builds the contents of an XYZ file from the test points, writing the
// columns in the order given. Supported column names are X, Y, Z, R, G,
// B, A and Intensity; values of any other column are written as 0.
static std::string buildXYZ(const std::vector<std::string>& columns, const std::string& newline = "\n")
{
	std::ostringstream ss;
	ss.precision(17);

	for (size_t i = 0; i < columns.size(); i++)
		ss << (i ? " " : "") << columns[i];
	ss << newline;

	for (const auto& p : TEST_POINTS)
	{
		for (size_t i = 0; i < columns.size(); i++)
		{
			const auto& c = columns[i];
			double v = 0;
			if (c == "X") v = p.x;
			else if (c == "Y") v = p.y;
			else if (c == "Z") v = p.z;
			else if (c == "R") v = p.r;
			else if (c == "G") v = p.g;
			else if (c == "B") v = p.b;
			else if (c == "A") v = p.a;
			else if (c == "x") v = p.x;
			else if (c == "y") v = p.y;
			else if (c == "z") v = p.z;
			else if (c == "r") v = p.r;
			else if (c == "g") v = p.g;
			else if (c == "b") v = p.b;
			else if (c == "a") v = p.a;
			else if (c == "Intensity" || c == "intensity" || c == "INTENSITY" || c == "InTeNsItY") v = p.intensity;
			ss << (i ? " " : "") << v;
		}
		ss << newline;
	}

	return ss.str();
}

static void expectPoint(
	XYZModelImportTestExtension& importer,
	double x, double y, double z,
	float r, float g, float b, float a)
{
	auto point = repo::core::model::PointData();
	ASSERT_TRUE(importer.getNextPointPublic(point));
	EXPECT_DOUBLE_EQ(point.position.x, x);
	EXPECT_DOUBLE_EQ(point.position.y, y);
	EXPECT_DOUBLE_EQ(point.position.z, z);
	EXPECT_FLOAT_EQ(point.colour.r, r);
	EXPECT_FLOAT_EQ(point.colour.g, g);
	EXPECT_FLOAT_EQ(point.colour.b, b);
	EXPECT_FLOAT_EQ(point.colour.a, a);
}

enum class ExpectedColour { None, RGB, RGBA, Intensity };

// Reads all test points from the importer and checks them against the
// expected values, then checks that no further points are returned.
static void expectAllPoints(XYZModelImportTestExtension& importer, ExpectedColour colour)
{
	for (const auto& p : TEST_POINTS)
	{
		switch (colour)
		{
		case ExpectedColour::None:
			expectPoint(importer, p.x, p.y, p.z, 0, 0, 0, 1);
			break;
		case ExpectedColour::RGB:
			expectPoint(importer, p.x, p.y, p.z, toUnit(p.r), toUnit(p.g), toUnit(p.b), 1);
			break;
		case ExpectedColour::RGBA:
			expectPoint(importer, p.x, p.y, p.z, toUnit(p.r), toUnit(p.g), toUnit(p.b), toUnit(p.a));
			break;
		case ExpectedColour::Intensity:
			expectPoint(importer, p.x, p.y, p.z, toUnit(p.intensity), toUnit(p.intensity), toUnit(p.intensity), 1);
			break;
		}
	}

	auto anotherPoint = repo::core::model::PointData();
	EXPECT_FALSE(importer.getNextPointPublic(anotherPoint));
}

static void checkImport(const std::string& name, const std::vector<std::string>& columns, ExpectedColour colour)
{
	SCOPED_TRACE(name);
	ModelImportConfig config = ModelImportConfig();
	XYZModelImportTestExtension importer(config);
	importer.loadFilePublic(writeTempXYZ(name, buildXYZ(columns)));
	expectAllPoints(importer, colour);
}

TEST(PointCloudImportXYZ, NoFile)
{
	ModelImportConfig config = ModelImportConfig();
	XYZModelImportTestExtension importer(config);

	auto path = std::filesystem::temp_directory_path() / "ut_xyz_thisFileDoesNotExist.xyz";
	std::filesystem::remove(path);
	EXPECT_THROW(importer.loadFilePublic(path.string()), repo::lib::RepoException);
}

TEST(PointCloudImportXYZ, PositionOnly)
{
	checkImport("Pos", { "X", "Y", "Z" }, ExpectedColour::None);
}

TEST(PointCloudImportXYZ, PositionAndIntensity)
{
	checkImport("PosIntensity", { "X", "Y", "Z", "Intensity" }, ExpectedColour::Intensity);
}

TEST(PointCloudImportXYZ, PositionAndColourRGB)
{
	checkImport("PosRGB", { "X", "Y", "Z", "R", "G", "B" }, ExpectedColour::RGB);
}

TEST(PointCloudImportXYZ, PositionAndColourRGBA)
{
	checkImport("PosRGBA", { "X", "Y", "Z", "R", "G", "B", "A" }, ExpectedColour::RGBA);
}

TEST(PointCloudImportXYZ, PositionColourRGBAndIntensity)
{
	// RGB takes precedence over intensity, regardless of column order
	checkImport("PosRGBIntensity", { "X", "Y", "Z", "R", "G", "B", "Intensity" }, ExpectedColour::RGB);
	checkImport("PosIntensityRGB", { "X", "Y", "Z", "Intensity", "R", "G", "B" }, ExpectedColour::RGB);
}

TEST(PointCloudImportXYZ, PositionColourRGBAAndIntensity)
{
	// RGBA takes precedence over intensity, regardless of column order
	checkImport("PosRGBAIntensity", { "X", "Y", "Z", "R", "G", "B", "A", "Intensity" }, ExpectedColour::RGBA);
	checkImport("PosIntensityRGBA", { "Intensity", "X", "Y", "Z", "R", "G", "B", "A" }, ExpectedColour::RGBA);
}

TEST(PointCloudImportXYZ, RejectsNonfiniteValues)
{
	const std::vector<std::string> tokens = { "nan", "inf", "-inf" };
	for (const auto& token : tokens)
	{
		for (size_t column = 0; column < 8; ++column)
		{
			SCOPED_TRACE(token);
			SCOPED_TRACE(column);
			std::ostringstream contents;
			contents << "X Y Z R G B A Intensity\n";
			for (size_t i = 0; i < 8; ++i)
				contents << (i ? " " : "") << (i == column ? token : "1");
			contents << '\n';

			ModelImportConfig config = ModelImportConfig();
			XYZModelImportTestExtension importer(config);
			importer.loadFilePublic(writeTempXYZ("Nonfinite", contents.str()));
			auto point = repo::core::model::PointData();
			EXPECT_THROW(importer.getNextPointPublic(point), repo::lib::RepoException);
		}
	}
}

TEST(PointCloudImportXYZ, ColumnsUnordered)
{
	checkImport("PosRGBAUnordered", { "B", "Y", "A", "R", "Z", "G", "X" }, ExpectedColour::RGBA);
	checkImport("PosIntensityUnordered", { "Intensity", "Z", "Y", "X" }, ExpectedColour::Intensity);
	checkImport("PosRGBAIntensityUnordered", { "A", "Intensity", "B", "X", "G", "Z", "R", "Y" }, ExpectedColour::RGBA);
}

TEST(PointCloudImportXYZ, UnknownColumnsIgnored)
{
	checkImport("PosUnknown", { "X", "Foo", "Y", "Z", "Bar" }, ExpectedColour::None);
	checkImport("PosRGBUnknown", { "X", "Y", "Z", "Nx", "R", "G", "B", "Ny" }, ExpectedColour::RGB);
}

TEST(PointCloudImportXYZ, CommentedHeader)
{
	ModelImportConfig config = ModelImportConfig();
	XYZModelImportTestExtension importer(config);
	importer.loadFilePublic(writeTempXYZ("CommentedHeader", "//" + buildXYZ({ "X", "Y", "Z", "R", "G", "B" })));
	expectAllPoints(importer, ExpectedColour::RGB);
}

TEST(PointCloudImportXYZ, HashCommentedHeader)
{
	const std::vector<std::string> prefixes = { "#", "# ", "// ", " #" };
	for (const auto& prefix : prefixes)
	{
		SCOPED_TRACE(prefix);
		ModelImportConfig config = ModelImportConfig();
		XYZModelImportTestExtension importer(config);
		importer.loadFilePublic(writeTempXYZ("HashCommentedHeader", prefix + buildXYZ({ "X", "Y", "Z", "R", "G", "B" })));
		expectAllPoints(importer, ExpectedColour::RGB);
	}
}

TEST(PointCloudImportXYZ, CaseInsensitiveColumns)
{
	checkImport("LowerCase", { "x", "y", "z", "r", "g", "b", "a" }, ExpectedColour::RGBA);
	checkImport("LowerIntensity", { "x", "y", "z", "intensity" }, ExpectedColour::Intensity);
	checkImport("UpperIntensity", { "X", "Y", "Z", "INTENSITY" }, ExpectedColour::Intensity);
	checkImport("MixedIntensity", { "x", "Y", "z", "InTeNsItY" }, ExpectedColour::Intensity);
}

TEST(PointCloudImportXYZ, WindowsLineEndings)
{
	ModelImportConfig config = ModelImportConfig();
	XYZModelImportTestExtension importer(config);
	importer.loadFilePublic(writeTempXYZ("CRLF", buildXYZ({ "X", "Y", "Z", "Intensity" }, "\r\n")));
	expectAllPoints(importer, ExpectedColour::Intensity);
}

TEST(PointCloudImportXYZ, ResetReader)
{
	ModelImportConfig config = ModelImportConfig();
	XYZModelImportTestExtension importer(config);
	importer.loadFilePublic(writeTempXYZ("Reset", buildXYZ({ "X", "Y", "Z", "R", "G", "B", "A" })));

	expectAllPoints(importer, ExpectedColour::RGBA);

	// After resetting the reader, we should be able to read the same data again
	importer.resetReaderPublic();
	expectAllPoints(importer, ExpectedColour::RGBA);
}

TEST(PointCloudImportXYZ, ValidColumnCombinations)
{
	const std::vector<std::pair<std::string, std::string>> headers = {
		{ "Pos", "X Y Z" },
		{ "PosIntensity", "X Y Z Intensity" },
		{ "PosRGB", "X Y Z R G B" },
		{ "PosRGBA", "X Y Z R G B A" },
		{ "PosRGBIntensity", "X Y Z R G B Intensity" },
		{ "PosRGBAIntensity", "X Y Z R G B A Intensity" },
	};

	for (auto& [name, header] : headers)
	{
		ModelImportConfig config = ModelImportConfig();
		XYZModelImportTestExtension importer(config);
		EXPECT_NO_THROW(importer.loadFilePublic(writeTempXYZ("Valid" + name, header + "\n"))) << header;
	}
}

TEST(PointCloudImportXYZ, InvalidColumnCombinations)
{
	const std::vector<std::pair<std::string, std::string>> headers = {
		{ "NoColumnDesc", "1 2 3 4 5 6" },
		{ "PosIncomplete", "X Y" },
		{ "PosIncompleteRGB", "X Y R G B" },
		{ "PosIncompleteIntensity", "X Y Intensity" },
		{ "IntensityOnly", "Intensity Foo" },
		{ "RGBIntensity", "R G B Intensity" },
		{ "PosRG", "X Y Z R G" },
		{ "PosRGIntensity", "X Y Z R G Intensity" },
		{ "PosA", "X Y Z A" },
		{ "PosAIntensity", "X Y Z A Intensity" },
		{ "PosRGA", "X Y Z R G A" },
	};

	for (auto& [name, header] : headers)
	{
		ModelImportConfig config = ModelImportConfig();
		XYZModelImportTestExtension importer(config);
		EXPECT_THROW(importer.loadFilePublic(writeTempXYZ("Invalid" + name, header + "\n")), repo::lib::RepoException) << header;
	}
}

TEST(PointCloudImportXYZ, NoPoints)
{
	ModelImportConfig config = ModelImportConfig();
	XYZModelImportTestExtension importer(config);
	importer.loadFilePublic(writeTempXYZ("NoPoints", "X Y Z R G B\n"));

	auto point = repo::core::model::PointData();
	EXPECT_FALSE(importer.getNextPointPublic(point));
}

TEST(PointCloudImportXYZ, WrongDelimiter)
{
	ModelImportConfig config = ModelImportConfig();
	XYZModelImportTestExtension importer(config);
	EXPECT_THROW(importer.loadFilePublic(writeTempXYZ("WrongDelimiter", "X,Y,Z,R,G,B\n1,2,3,4,5,6\n")), repo::lib::RepoException);
}

TEST(PointCloudImportXYZ, RejectsMalformedNumericTokens)
{
	const std::vector<std::string> rows = {
		"1junk 2 3 4 5 6 7",
		"1 2 3suffix 4 5 6 7",
		"1 2 3 4 5x 6 7",
		"1 2 3 4 5 6 7extra",
		"1 2 3 4 5 6 1e",
		"not-a-number 2 3 4 5 6 7",
		"1e9999 2 3 4 5 6 7",
	};

	for (const auto& row : rows)
	{
		SCOPED_TRACE(row);
		ModelImportConfig config = ModelImportConfig();
		XYZModelImportTestExtension importer(config);
		importer.loadFilePublic(writeTempXYZ("MalformedNumericToken", "X Y Z R G B Intensity\n" + row + "\n"));
		auto point = repo::core::model::PointData();
		EXPECT_THROW(importer.getNextPointPublic(point), repo::lib::RepoException);
	}
}

TEST(PointCloudImportXYZ, RejectsIncompleteDataRows)
{
	const std::vector<std::pair<std::string, std::string>> cases = {
		{ "X Y Z", "\n" },
		{ "X Y Z", "   \r\n" },
		{ "X Y Z", "1 2\n" },
		{ "X Y Z R G B", "1 2 3 4 5   \n" },
		{ "X Y Z Intensity", "1 2 3" },
		{ "X Y Z Foo", "1 2 3\n" },
	};

	for (const auto& [header, row] : cases)
	{
		SCOPED_TRACE(header + ": " + row);
		ModelImportConfig config = ModelImportConfig();
		XYZModelImportTestExtension importer(config);
		importer.loadFilePublic(writeTempXYZ("IncompleteDataRow", header + "\n" + row));
		auto point = repo::core::model::PointData();
		EXPECT_THROW(importer.getNextPointPublic(point), repo::lib::RepoException);

		// Resetting for another import pass must reject the same row again.
		importer.resetReaderPublic();
		EXPECT_THROW(importer.getNextPointPublic(point), repo::lib::RepoException);
	}
}

TEST(PointCloudImportXYZ, AcceptsCompleteRowsWithExtraSpacesAndColumns)
{
	ModelImportConfig config = ModelImportConfig();
	XYZModelImportTestExtension importer(config);
	importer.loadFilePublic(writeTempXYZ("CompleteRowWithSpaces", "X Y Z Foo\n  1  2 3 ignored extra  \n"));
	expectPoint(importer, 1, 2, 3, 0, 0, 0, 1);
	auto point = repo::core::model::PointData();
	EXPECT_FALSE(importer.getNextPointPublic(point));
}

TEST(PointCloudImportXYZ, AcceptsCompleteNumericTokensAndIgnoresUnknownColumns)
{
	ModelImportConfig config = ModelImportConfig();
	XYZModelImportTestExtension importer(config);
	importer.loadFilePublic(writeTempXYZ("CompleteNumericTokens", "X Foo Y Z Intensity\n1e2 1junk -2.5e-1 3.125 255\n"));
	expectPoint(importer, 100, -0.25, 3.125, 1, 1, 1, 1);
	auto point = repo::core::model::PointData();
	EXPECT_FALSE(importer.getNextPointPublic(point));
}

TEST(PointCloudImportXYZ, ImportsAndOptimizesInTargetUnits)
{
	using repo::lib::ModelUnits;
	using repo::lib::RepoVector3D64;

	for (const auto& [target, scale] : std::vector<std::pair<ModelUnits, double>>{
		{ ModelUnits::METRES, 0.001 },
		{ ModelUnits::MILLIMETRES, 1.0 },
		{ ModelUnits::UNKNOWN, 1.0 } })
	{
		SCOPED_TRACE(static_cast<int>(target));
		auto revId = repo::lib::RepoUUID::createUUID();
		const std::string database = "PCImportTestXYZ";
		const std::string project = "TargetUnits";
		ModelImportConfig config(revId, database, project);
		config.targetUnits = target;
		XYZModelImport importer(config);
		auto handler = getHandler();
		uint8_t err = 255;
		auto path = writeTempXYZ("TargetUnits", "X Y Z\n1000 2000 3000\n9000 6000 5000\n");
		auto scene = std::unique_ptr<repo::core::model::RepoScene>(
			importer.importModel(path, "TargetUnits.xyz", handler, err));

		ASSERT_THAT(scene, Ne(nullptr));
		EXPECT_EQ(err, 0);
		EXPECT_TRUE(importer.appliesUnitConversion());
		EXPECT_EQ(importer.getUnits(), ModelUnits::MILLIMETRES);
		EXPECT_THAT(scene->getWorldOffset(), ElementsAre(1000 * scale, 3000 * scale, -6000 * scale));
		auto bounds = scene->getSceneBoundingBox();
		EXPECT_THAT(bounds.min(), Eq(RepoVector3D64(0, 0, 0)));
		EXPECT_THAT(bounds.max(), Eq(RepoVector3D64(8000 * scale, 8000 * scale, 8000 * scale)));

		checkChunkCorrectness(database, project, revId, bounds, 1);

		TestPCExport exporter(handler.get(), database, project, revId, scene->getWorldOffset(), bounds);
		repo::manipulator::modeloptimizer::PointCloudOptimizer optimizer(handler.get(), &exporter, 1);
		optimizer.processScene(database, project, revId, bounds);
		EXPECT_TRUE(exporter.isFinalised());

		std::vector<std::vector<float>> exportedPoints;
		for (const auto& node : exporter.getExportedNodes())
		{
			for (const auto& point : node.pointData)
			{
				GenericPoint generic{};
				generic.push(point);
				exportedPoints.push_back(generic.data);
			}
		}
		EXPECT_THAT(exportedPoints, UnorderedElementsAre(
			std::vector<float>{ 0, 0, static_cast<float>(4000 * scale), 0, 0, 0, 1 },
			std::vector<float>{ static_cast<float>(8000 * scale), static_cast<float>(2000 * scale), 0, 0, 0, 0, 1 }));
	}
}
