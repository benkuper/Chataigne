/*
  ==============================================================================

    VisualizerView.cpp

  ==============================================================================
*/

#include "VisualizerView.h"

namespace VisualizerColours
{
	const juce::Colour panel{ 0xff16191e };
	const juce::Colour gridMinor{ 0xff2c333d };
	const juce::Colour gridMajor{ 0xff3d4856 };
	const juce::Colour origin{ 0xff6ff2c0 };
	const juce::Colour axisX{ 0xffe4574f };
	const juce::Colour axisY{ 0xff5fd8a0 };
	const juce::Colour axisZ{ 0xff5aa0ff };
}

VisualizerView::VisualizerView(const String& contentName) :
	ShapeShifterContentComponent(contentName)
{
	setWantsKeyboardFocus(false);
}

VisualizerView::~VisualizerView() = default;

VisualizerView::ProjectedPoint VisualizerView::project(float x, float y, float z, bool axisOverlay) const
{
	const float cy = cosf(yaw * juce::MathConstants<float>::pi / 180.0f);
	const float sy = sinf(yaw * juce::MathConstants<float>::pi / 180.0f);
	const float cp = cosf(pitch * juce::MathConstants<float>::pi / 180.0f);
	const float sp = sinf(pitch * juce::MathConstants<float>::pi / 180.0f);

	// Yaw around Y axis
	const float rx = x * cy - z * sy;
	const float rz = x * sy + z * cy;

	// Pitch around X axis
	const float ry = y * cp - rz * sp;
	const float rz2 = y * sp + rz * cp;

	const float denom = juce::jmax(0.1f, distance - rz2);
	const float f = juce::jmin(getWidth(), getHeight()) * 0.75f;

	const float scale = axisOverlay ? 0.22f : 1.0f;
	const float cx = axisOverlay ? 34.0f : getWidth() * 0.5f;
	const float cyScreen = axisOverlay ? (float) getHeight() - 26.0f : getHeight() * 0.5f;

	return { cx + rx * f * scale / denom, cyScreen - ry * f * scale / denom, rz2 };
}

void VisualizerView::drawProjectedLine(juce::Graphics& g, float x1, float y1, float z1, float x2, float y2, float z2,
	juce::Colour colour, float thickness, bool axisOverlay) const
{
	const auto a = project(x1, y1, z1, axisOverlay);
	const auto b = project(x2, y2, z2, axisOverlay);
	g.setColour(colour);
	g.drawLine(a.x, a.y, b.x, b.y, thickness);
}

void VisualizerView::drawAxes(juce::Graphics& g)
{
	// Colored axes in the bottom-left corner, like in 3D editors.
	drawProjectedLine(g, 0, 0, 0, 2.0f, 0, 0, VisualizerColours::axisX, 2.0f, true);
	drawProjectedLine(g, 0, 0, 0, 0, 2.0f, 0, VisualizerColours::axisY, 2.0f, true);
	drawProjectedLine(g, 0, 0, 0, 0, 0, 2.0f, VisualizerColours::axisZ, 2.0f, true);
}

void VisualizerView::paint(juce::Graphics& g)
{
	g.fillAll(VisualizerColours::panel);

	// Horizon grid on the XZ plane (y = 0).
	for (int i = -10; i <= 10; ++i)
	{
		const bool major = (i % 5 == 0);
		drawProjectedLine(g, (float) i, 0, -10, (float) i, 0, 10,
			major ? VisualizerColours::gridMajor : VisualizerColours::gridMinor, major ? 1.4f : 0.8f);
		drawProjectedLine(g, -10, 0, (float) i, 10, 0, (float) i,
			major ? VisualizerColours::gridMajor : VisualizerColours::gridMinor, major ? 1.4f : 0.8f);
	}

	// Origin point (center of all coordinates).
	const auto o = project(0, 0, 0, false);
	g.setColour(VisualizerColours::origin);
	g.drawEllipse(o.x - 5.0f, o.y - 5.0f, 10.0f, 10.0f, 1.6f);
	g.drawLine(o.x - 8.0f, o.y, o.x + 8.0f, o.y, 1.4f);
	g.drawLine(o.x, o.y - 8.0f, o.x, o.y + 8.0f, 1.4f);

	drawAxes(g);
}

void VisualizerView::mouseDown(const juce::MouseEvent& e)
{
	dragStartPos = e.getPosition();
	dragStartYaw = yaw;
	dragStartPitch = pitch;
	dragStartDistance = distance;
}

void VisualizerView::mouseDrag(const juce::MouseEvent& e)
{
	if (e.mods.isMiddleButtonDown() || e.mods.isLeftButtonDown())
	{
		yaw = dragStartYaw + (e.x - dragStartPos.x) * 0.5f;
		pitch = juce::jlimit(-85.0f, 85.0f, dragStartPitch + (e.y - dragStartPos.y) * 0.5f);
		repaint();
	}
}

void VisualizerView::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
	distance = juce::jlimit(3.0f, 60.0f, distance * expf(-wheel.deltaY * 0.18f));
	repaint();
}
