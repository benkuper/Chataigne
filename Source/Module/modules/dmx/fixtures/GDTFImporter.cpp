/*
  ==============================================================================

	GDTFImporter.cpp
	Created: 25 Nov 2026
	Author:  eightbit6510

	Minimal GDTF subset importer: manufacturer, name, DMX modes, channels,
	defaults and 8/16-bit resolution. Geometry / wheels / macros are ignored.

  ==============================================================================
*/

#include "Module/ModuleIncludes.h"

String GDTFImporter::attributeToFunction(const String& attribute)
{
	return attribute.isNotEmpty() ? attribute : "NoFeature";
}

int GDTFImporter::parseDefaultValue(const String& defaultStr, int resolution)
{
	if (defaultStr.isEmpty()) return 0;

	// Formats seen in GDTF: "128", "128/1", "0.5", "32768/2"
	String s = defaultStr.trim();
	if (s.containsChar('/'))
	{
		StringArray parts;
		parts.addTokens(s, "/", "");
		if (parts.size() >= 2)
		{
			double num = parts[0].getDoubleValue();
			double den = jmax(1.0, parts[1].getDoubleValue());
			double norm = num / den;
			int maxV = resolution >= 16 ? 65535 : 255;
			return jlimit(0, maxV, (int)std::round(norm * maxV));
		}
	}

	if (s.containsChar('.'))
	{
		int maxV = resolution >= 16 ? 65535 : 255;
		return jlimit(0, maxV, (int)std::round(s.getDoubleValue() * maxV));
	}

	return s.getIntValue();
}

bool GDTFImporter::importFile(const File& gdtfFile, FixtureDefinition& out, String* errorMessage)
{
	if (!gdtfFile.existsAsFile())
	{
		if (errorMessage) *errorMessage = "File not found";
		return false;
	}

	ZipFile zip(gdtfFile);
	if (zip.getNumEntries() <= 0)
	{
		if (errorMessage) *errorMessage = "Not a valid GDTF zip";
		return false;
	}

	const ZipFile::ZipEntry* descEntry = nullptr;
	for (int i = 0; i < zip.getNumEntries(); ++i)
	{
		auto* e = zip.getEntry(i);
		if (e == nullptr) continue;
		String n = e->filename.fromLastOccurrenceOf("/", false, false);
		if (n.equalsIgnoreCase("description.xml"))
		{
			descEntry = e;
			break;
		}
	}

	if (descEntry == nullptr)
	{
		if (errorMessage) *errorMessage = "description.xml missing in GDTF";
		return false;
	}

	std::unique_ptr<InputStream> stream(zip.createStreamForEntry(*descEntry));
	if (stream == nullptr)
	{
		if (errorMessage) *errorMessage = "Could not read description.xml";
		return false;
	}

	XmlDocument doc(stream->readEntireStreamAsString());
	std::unique_ptr<XmlElement> root(doc.getDocumentElement());
	if (root == nullptr)
	{
		if (errorMessage) *errorMessage = "Invalid description.xml";
		return false;
	}

	XmlElement* fixtureType = root->getTagName() == "FixtureType" ? root.get() : root->getChildByName("FixtureType");
	if (fixtureType == nullptr)
	{
		// Some files use GDTF as root with FixtureType child already handled; try root attributes
		fixtureType = root.get();
	}

	out = FixtureDefinition();
	out.manufacturer = fixtureType->getStringAttribute("Manufacturer", "Unknown");
	out.name = fixtureType->getStringAttribute("Name", gdtfFile.getFileNameWithoutExtension());
	out.key = out.getKey();

	XmlElement* dmxModes = fixtureType->getChildByName("DMXModes");
	if (dmxModes == nullptr)
	{
		if (errorMessage) *errorMessage = "No DMXModes in GDTF";
		return false;
	}

	for (auto* modeXml : dmxModes->getChildWithTagNameIterator("DMXMode"))
	{
		FixtureModeDef mode;
		mode.name = modeXml->getStringAttribute("Name", "Mode");

		XmlElement* channelsXml = modeXml->getChildByName("DMXChannels");
		if (channelsXml == nullptr) continue;

		// Collect channels sorted by Offset. Skip InitialFunction-only virtuals without Offset.
		struct PendingChannel
		{
			int offset = 0;
			FixtureChannelDef channel;
		};
		Array<PendingChannel> pending;

		for (auto* chXml : channelsXml->getChildWithTagNameIterator("DMXChannel"))
		{
			String offsetStr = chXml->getStringAttribute("Offset", "");
			if (offsetStr.isEmpty()) continue;

			StringArray offsets;
			offsets.addTokens(offsetStr, ",", "");
			if (offsets.isEmpty()) continue;

			int offset = offsets[0].getIntValue();
			int resolution = offsets.size() >= 2 ? 16 : 8;

			FixtureChannelDef channel;
			channel.resolution = resolution;

			XmlElement* logical = chXml->getChildByName("LogicalChannel");
			String attribute = logical != nullptr ? logical->getStringAttribute("Attribute", "") : "";
			channel.function = attributeToFunction(attribute);

			XmlElement* functionXml = nullptr;
			if (logical != nullptr) functionXml = logical->getChildByName("ChannelFunction");
			if (functionXml == nullptr) functionXml = chXml->getChildByName("ChannelFunction");

			if (functionXml != nullptr)
			{
				channel.name = functionXml->getStringAttribute("Name", attribute.isNotEmpty() ? attribute : ("Channel " + String(offset)));
				String defStr = functionXml->getStringAttribute("Default", chXml->getStringAttribute("Default", "0"));
				channel.defaultValue = parseDefaultValue(defStr, resolution);
			}
			else
			{
				channel.name = attribute.isNotEmpty() ? attribute : ("Channel " + String(offset));
				channel.defaultValue = parseDefaultValue(chXml->getStringAttribute("Default", "0"), resolution);
			}

			pending.add({ offset, channel });
		}

		struct OffsetComparator
		{
			static int compareElements(const PendingChannel& a, const PendingChannel& b) { return a.offset - b.offset; }
		};
		OffsetComparator cmp;
		pending.sort(cmp);

		for (auto& p : pending) mode.channels.add(p.channel);
		if (mode.channels.size() > 0) out.modes.add(mode);
	}

	if (out.modes.isEmpty())
	{
		if (errorMessage) *errorMessage = "No usable DMX channels found";
		return false;
	}

	return true;
}
