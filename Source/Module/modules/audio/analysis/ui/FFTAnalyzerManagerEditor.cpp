/*
  ==============================================================================

	FFTAnalyzerEditor.cpp
	Created: 14 May 2019 4:11:23pm
	Author:  bkupe

  ==============================================================================
*/

FFTAnalyzerManagerEditor::FFTAnalyzerManagerEditor(FFTAnalyzerManager* _manager, bool isRoot) :
	GenericManagerEditor(_manager, isRoot),
	analyzerManager(_manager),
	viz(_manager)
{
	addAndMakeVisible(&viz);

	resized();
}

FFTAnalyzerManagerEditor::~FFTAnalyzerManagerEditor()
{

}

void FFTAnalyzerManagerEditor::resizedInternalContent(Rectangle<int>& r)
{
	viz.setBounds(r.withHeight(96));
	r.translate(0, viz.getHeight() + 10);
	GenericManagerEditor::resizedInternalContent(r);
}

FFTAnalyzerManagerEditor::FFTViz::FFTViz(FFTAnalyzerManager* manager) :
	UITimerTarget(ORGANICUI_DEFAULT_TIMER, "FFTViz", true),
	analyzerManager(manager) 
{
	analyzerManager->addAsyncFFTAnalyzerListener(this);
}

FFTAnalyzerManagerEditor::FFTViz::~FFTViz()
{
	if(analyzerManager != nullptr) analyzerManager->removeAsyncFFTAnalyzerListener(this);
}

namespace
{
// Inverse of the spectrum curve: skewed = 1 - (1 - x)^0.2, so x = 1 - (1 - skewed)^5.
float xForFrequency(float hz, float nyquist, float width)
{
	if (nyquist <= 0.f || hz <= 0.f || hz >= nyquist)
		return -1.f;

	const float skewed = hz / nyquist;
	const float xNorm = 1.f - std::pow(1.f - skewed, 5.f);
	return xNorm * width;
}

String frequencyLabel(float hz)
{
	if (hz >= 1000.f)
	{
		const float kilo = hz / 1000.f;
		if (std::abs(kilo - std::round(kilo)) < 0.05f)
			return String((int)std::round(kilo)) + "k";
		return String(kilo, 1) + "k";
	}

	return String((int)std::round(hz));
}

void drawFrequencyScale(Graphics& g, Rectangle<int> scale, float sampleRate)
{
	const float nyquist = sampleRate * 0.5f;
	if (nyquist < 1000.f || scale.getWidth() < 20)
		return;

	g.setColour(TEXT_COLOR.withAlpha(0.35f));
	g.drawHorizontalLine(scale.getY(), (float)scale.getX(), (float)scale.getRight());

	g.setFont(9.0f);
	const Font font = g.getCurrentFont();

	Array<float> anchors;
	Array<float> detail;
	for (float decade = 10.f; decade < nyquist; decade *= 10.f)
	{
		anchors.add(decade);
		if (2.f * decade < nyquist) detail.add(2.f * decade);
		if (5.f * decade < nyquist) detail.add(5.f * decade);
	}

	Array<Rectangle<int>> placed;
	auto tryPlace = [&](float hz)
	{
		const float x = xForFrequency(hz, nyquist, (float)scale.getWidth());
		if (x < 0.f)
			return;

		const String text = frequencyLabel(hz);
		const int textWidth = font.getStringWidth(text) + 2;
		int left = (int)std::round(x - textWidth * 0.5f);
		left = jlimit(0, jmax(0, scale.getWidth() - textWidth), left);

		Rectangle<int> box(scale.getX() + left, scale.getY() + 2, textWidth, scale.getHeight() - 2);
		for (const auto& previous : placed)
			if (previous.expanded(4, 0).intersects(box))
				return;

		placed.add(box);
		const int tickX = scale.getX() + (int)std::round(x);
		g.setColour(TEXT_COLOR.withAlpha(0.45f));
		g.drawVerticalLine(tickX, (float)scale.getY(), (float)scale.getY() + 3.f);
		g.setColour(TEXT_COLOR.withAlpha(0.8f));
		g.drawText(text, box, Justification::centredTop, false);
	};

	for (float hz : anchors)
		tryPlace(hz);
	for (float hz : detail)
		tryPlace(hz);
}
}

void FFTAnalyzerManagerEditor::FFTViz::paint(Graphics& g)
{
	if (!isShowing()) return;

	Rectangle<int> area = getLocalBounds();

	g.setColour(BG_COLOR.darker());
	g.fillRect(area);

	auto scale = area.removeFromBottom(16);
	auto plot = area;

	if (analyzerManager->enabled->boolValue())
	{
		Path fftPath;
		fftPath.startNewSubPath(plot.getRelativePoint(0.f, 1.0f).toFloat());

		float scopeData[analyzerManager->scopeSize];
		analyzerManager->copyScopeData(scopeData);
		for (int i = 0; i < analyzerManager->scopeSize; ++i)
		{
			fftPath.lineTo(plot.getRelativePoint(i * 1.0f / analyzerManager->scopeSize, 1 - scopeData[i]).toFloat());
		}

		fftPath.lineTo(plot.getRelativePoint(1.0f, 1.0f).toFloat());
		fftPath.closeSubPath();

		g.setColour(Colours::white.withAlpha(.1f));
		g.fillPath(fftPath);

		g.addTransform(AffineTransform().translated(plot.getPosition()));

		for (auto& i : analyzerManager->items)
		{
			Path path;
			float iPos = i->position->floatValue() * plot.getWidth();
			float iSize = i->size->floatValue() * plot.getWidth();
			path.startNewSubPath({ iPos - iSize / 2, (float)plot.getHeight() });
			path.cubicTo({ iPos - iSize / 4, (float)plot.getHeight() }, { iPos - iSize / 4, 0 }, { iPos, 0 });
			path.cubicTo({ iPos + iSize / 4, 0 }, { iPos + iSize / 4, (float)plot.getHeight() }, { iPos + iSize / 2, (float)plot.getHeight() });
			path.closeSubPath();

			Colour c = i->enabled->boolValue() ? i->itemColor->getColor() : Colours::grey;
			g.setColour(c.withAlpha(.2f));
			g.fillPath(path);
			g.setColour(i->itemColor->getColor().withAlpha(.5f));
			g.strokePath(path, PathStrokeType(1));
		}

		g.addTransform(AffineTransform().translated(-plot.getPosition().toFloat()));
	}

	drawFrequencyScale(g, scale, analyzerManager->getAnalysisSampleRate());

	validatePaint();
}

void FFTAnalyzerManagerEditor::FFTViz::handlePaintTimerInternal()
{
	if (isShowing()) repaint();
}

void FFTAnalyzerManagerEditor::FFTViz::newMessage(const FFTAnalyzerManager::FFTAnalyzerEvent& e)
{
	if (e.type == e.DATA_UPDATED) shouldRepaint = true;
}
