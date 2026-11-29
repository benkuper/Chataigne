/*
  ==============================================================================

	GDTFImporter.h
	Created: 25 Nov 2026
	Author:  eightbit6510

  ==============================================================================
*/

#pragma once

class GDTFImporter
{
public:
	// Import a .gdtf (zip) into a FixtureDefinition. Returns false on failure.
	static bool importFile(const File& gdtfFile, FixtureDefinition& out, String* errorMessage = nullptr);

private:
	static int parseDefaultValue(const String& defaultStr, int resolution);
	static String attributeToFunction(const String& attribute);
};
