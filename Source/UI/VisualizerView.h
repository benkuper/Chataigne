/*
  ==============================================================================

    VisualizerView.h

    Simple 3D visualizer window (ShapeShifter panel): a grid on the horizon
    with an origin point, colored axes in the bottom-left corner and orbit
    navigation (drag with the middle mouse button, scroll to zoom).

  ==============================================================================
*/

#pragma once

#include "JuceHeader.h"

class VisualizerView : public ShapeShifterContentComponent
{
public:
	VisualizerView(const String& contentName);
	~VisualizerView() override;

	static ShapeShifterContent* create(const String& contentName) { return new VisualizerView(contentName); }

	void paint(juce::Graphics& g) override;

	void mouseDown(const juce::MouseEvent& e) override;
	void mouseDrag(const juce::MouseEvent& e) override;
	void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

private:
	struct ProjectedPoint
	{
		float x = 0.0f, y = 0.0f, depth = 0.0f;
	};

	ProjectedPoint project(float x, float y, float z, bool axisOverlay = false) const;
	void drawProjectedLine(juce::Graphics& g, float x1, float y1, float z1, float x2, float y2, float z2,
		juce::Colour colour, float thickness = 1.0f, bool axisOverlay = false) const;
	void drawAxes(juce::Graphics& g);

	float yaw = 35.0f;
	float pitch = 22.0f;
	float distance = 14.0f;

	juce::Point<int> dragStartPos;
	float dragStartYaw = 0.0f;
	float dragStartPitch = 0.0f;
	float dragStartDistance = 0.0f;

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VisualizerView)
};
