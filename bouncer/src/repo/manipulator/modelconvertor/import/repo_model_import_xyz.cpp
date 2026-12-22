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

#include "repo_model_import_xyz.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <string_view>


using namespace repo::manipulator::modelconvertor;

XYZModelImport::XYZModelImport(const ModelImportConfig& settings) : 
	AbstractPointCloudImport(settings)
{
	// XYZ files do not have metadata to indicate the unit.
	// For ease of use, we default to millimetres.
	modelUnits = repo::lib::ModelUnits::MILLIMETRES;
}

repo::manipulator::modelconvertor::XYZModelImport::~XYZModelImport()
{
	if (fileStream.is_open())
		fileStream.close();
}

bool repo::manipulator::modelconvertor::XYZModelImport::getNextPoint(repo::core::model::PointData& point)
{
	if (!fileStream.is_open())
		throw repo::lib::RepoException("XYZ file stream closed unexpectedly!");

	// This method is called once per point, so we want to avoid per-call heap
	// allocations:
	// The line buffer is a member whose capacity is reused.
	// Tokens are string_views into that buffer.
	// Testing the result of getline (instead of eof() beforehand) also avoids
	// returning a bogus point when the file ends with a trailing newline.

	if (!std::getline(fileStream, lineBuffer))
		return false;

	// Files may have Windows (CRLF) line endings, in which case getline leaves
	// a trailing '\r' that would corrupt the last token.
	// To avoid that, we strip it here.
	if (!lineBuffer.empty() && lineBuffer.back() == '\r')
		lineBuffer.pop_back();

	// Default the alpha channel of the point to 1.0f so that
	// files that have no alpha column don't produce invisible
	// point clouds
	point.colour.a = 1.f;

	const std::string_view line(lineBuffer);
	size_t pos = 0;
	size_t column = 0;

	// Stop at the end of the line, or at the end of the schema, so that rows
	// with more values than the schema describes cannot index out of bounds.
	while (pos < line.size() && column < schema.size())
	{
		// Find the token bounds (delimiter is ' ') without copying
		size_t end = line.find(' ', pos);
		if (end == std::string_view::npos)
			end = line.size();

		const char* first = line.data() + pos;
		const char* last = line.data() + end;
		pos = end + 1;

		// Skip empty tokens (e.g. repeated or trailing spaces). They do not
		// consume a schema column.
		if (first == last)
			continue;

		const auto type = schema[column++];

		// Values of unknown columns are skipped
		if (type == ColumnType::UNKNOWN)
			continue;

		// from_chars does not allocate, is locale independent, and does not throw
		double value = 0;
		const auto res = std::from_chars(first, last, value);
		
		// Require a complete, finite value; nonfinite coordinates cannot safely
		// be projected onto the point cloud grid.
		if (res.ec != std::errc() || res.ptr != last || !std::isfinite(value))
			throw repo::lib::RepoException("Failed to parse value in XYZ file: " + std::string(first, last));

		// Colour values are stored as 0-255 in the file and 0-1 in the point
		switch (type)
		{
		case ColumnType::PosX:
			point.position.x = value;
			break;
		case ColumnType::PosY:
			point.position.y = value;
			break;
		case ColumnType::PosZ:
			point.position.z = value;
			break;
		case ColumnType::ColR:
			point.colour.r = static_cast<float>(value / 255);
			break;
		case ColumnType::ColG:
			point.colour.g = static_cast<float>(value / 255);
			break;
		case ColumnType::ColB:
			point.colour.b = static_cast<float>(value / 255);
			break;
		case ColumnType::ColA:
			point.colour.a = static_cast<float>(value / 255);
			break;
		case ColumnType::Intensity:
			// Intensity is only used for the colour if RGB(A) is absent
			if (!hasRGB)
			{
				const float intensity = static_cast<float>(value / 255);
				point.colour.r = intensity;
				point.colour.g = intensity;
				point.colour.b = intensity;
				point.colour.a = 1.f;
			}
			break;
		default:
			break;
		}
	}

	// A short row must not become a point with default coordinates or colours.
	// Unknown columns also occupy schema positions and must be present.
	if (column != schema.size())
		throw repo::lib::RepoException("Incomplete data row in XYZ file");

	return true;
}

void XYZModelImport::resetReader()
{
	// Clear flags and reset seeker head
	fileStream.clear();
	fileStream.seekg(0, std::ios::beg);
	
	// Skip first line again because we already have the schema
	fileStream.ignore(std::numeric_limits<std::streamsize>::max(), fileStream.widen('\n'));
}

void XYZModelImport::loadFile(std::string filePath)
{
	repoInfo << "IMPORT [" << filePath << "]";

	//check if a file exist first
	std::ifstream fs(std::filesystem::u8path(filePath));
	if (!fs.is_open() || !fs.good())
	{
		std::string err = "Failed to find file: " + filePath;
		throw repo::lib::RepoException(err);
	}

	repoInfo << "=== IMPORTING MODEL WITH XYZ IMPORTER ===";

	try {
		fileStream = std::ifstream(filePath, std::ios_base::in);
	}
	catch (std::exception ex)
	{
		std::string err = "Error creating file stream: " + std::string(ex.what());
		throw repo::lib::RepoException(err);
	}

	// Get first line for identification of the categories
	std::string line;
	std::getline(fileStream, line);

	// Files may have Windows (CRLF) line endings; strip the trailing '\r' so
	// that the last column name is still recognised.
	if (!line.empty() && line.back() == '\r')
		line.pop_back();

	// Remove a leading comment marker ("//" or "#") from the first line (if present)
	const std::size_t start = line.find_first_not_of(' ');
	if (start != std::string::npos)
	{
		if (line.compare(start, 2, "//") == 0)
			line.erase(start, 2);
		else if (line.compare(start, 1, "#") == 0)
			line.erase(start, 1);
	}

	// Split the line by delimiter " " to get schema
	std::stringstream ss(line);
	std::string item;
	schema.clear();
	char delim = ' ';

	// We use a bitmask to keep track of the required columns
	// Bit 0: X
	// Bit 1: Y
	// Bit 2: Z
	// Bit 3: R
	// Bit 4: G
	// Bit 5: B
	// Bit 6: A
	// Bit 7: Intensity
	uint8_t mask = 0;

	while (std::getline(ss, item, delim))
	{
		// Skip empty tokens (e.g. a space after the comment marker or repeated
		// spaces), consistent with how data rows are parsed.
		if (item.empty())
			continue;

		// Column names are matched case-insensitively
		std::transform(item.begin(), item.end(), item.begin(),
			[](unsigned char c) { return static_cast<char>(std::toupper(c)); });

		if (item == "X")
		{
			schema.push_back(ColumnType::PosX);
			mask |= 1;
		}
		else if (item == "Y")
		{
			schema.push_back(ColumnType::PosY);
			mask |= (1 << 1);
		}
		else if (item == "Z")
		{
			schema.push_back(ColumnType::PosZ);
			mask |= (1 << 2);
		}
		else if (item == "R")
		{
			schema.push_back(ColumnType::ColR);
			mask |= (1 << 3);
		}
		else if (item == "G")
		{
			schema.push_back(ColumnType::ColG);
			mask |= (1 << 4);
		}
		else if (item == "B")
		{
			schema.push_back(ColumnType::ColB);
			mask |= (1 << 5);
		}
		else if (item == "A")
		{
			schema.push_back(ColumnType::ColA);
			mask |= (1 << 6);
		}
		else if (item == "INTENSITY")
		{
			schema.push_back(ColumnType::Intensity);
			mask |= (1 << 7);
		}
		else
			schema.push_back(ColumnType::UNKNOWN);
	}

	if (schema.size() == 1)
	{
		throw repo::lib::RepoException("Failed to split column description. Wrong delimiter?");
	}
	else if (mask == 0)
	{
		throw repo::lib::RepoException("Could not read point cloud schema. Column descriptions missing?");
	}

	// Position (XYZ) is always required. Colour may be absent, RGB or RGBA.
	// Intensity is optional and may be combined with any of these.
	const uint8_t posBits = mask & 0x07;
	const uint8_t colBits = (mask >> 3) & 0x0F;
	if (posBits != 0x07 || (colBits != 0x00 && colBits != 0x07 && colBits != 0x0F))
	{
		throw repo::lib::RepoException("Required Columns missing. Incomplete position or column information");
	}

	hasRGB = colBits != 0;
}

repo::core::model::RepoScene* XYZModelImport::importModel(std::string filePath, std::string fileName, std::shared_ptr<repo::core::handler::AbstractDatabaseHandler> handler, uint8_t& errMsg)
{
	// We are just calling the implementation in the abstract point cloud importer
	// since that takes care of the actual loading.
	return AbstractPointCloudImport::importModel(filePath, fileName, handler, errMsg);
}
