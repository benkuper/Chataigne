/*
  ==============================================================================

    VideoMonitorOutModule.cpp
    Created: 28 Sep 2026

    See VideoMonitorOutModule.h

  ==============================================================================
*/
#include "Module/ModuleIncludes.h"
#include "VideoMonitorOutModule.h"
#include "TimeMachine/Sequence/layers/video/VideoRouteId.h"
#include <cstring>

#if JUCE_WINDOWS
#include <windows.h>
#endif

using namespace juce;

namespace
{
	constexpr float kHandleHitRadius = 28.0f;

	float lastHandlePixel(int extent)
	{
		return (float) jmax(1, extent - 1);
	}

	float dragHandleCoordinate(float start, float mouseDown, float mouse, int extent)
	{
		if (mouse == mouseDown) return start;
		const float last = lastHandlePixel(extent);
		// A grab off-center must not jump, but the outermost pixel still maps
		// to exactly 0 or 100% in the direction of the drag.
		if (start >= 0.0f && start <= 1.0f && mouseDown >= 0.0f && mouseDown < (float) extent)
		{
			const float anchor = jmin(mouseDown, last);
			if (mouse < 0.0f) return jmax(-0.5f, mouse / last);
			// The last logical pixel can contain fractional mouse positions on a
			// scaled display. Only allow overscan once the pointer leaves it.
			if (mouse >= last) return jlimit(1.0f, 1.5f, 1.0f + (mouse - (float) extent) / last);
			if (mouse < anchor) return start * (mouse / anchor);
			return 1.0f - (1.0f - start) * ((last - mouse) / (last - anchor));
		}
		return jlimit(-0.5f, 1.5f, start + (mouse - mouseDown) / last);
	}

	FloatParameter* addCornerParam(ControllableContainer& parent, const String& name, float defaultValue)
	{
		return parent.addFloatParameter(name, name + " corner position in % of the output window", defaultValue, -50.0f, 150.0f);
	}
}

// =============================================================================
// VideoMonitorOutWindow
// =============================================================================

VideoMonitorOutWindow::VideoMonitorOutWindow(VideoMonitorOutModule* _module) :
	module(_module)
{
	setOpaque(true);
	setWantsKeyboardFocus(true);

	surface = CompositionRenderer::CompositionSurface::create(VideoGLContext::getInstance(),
		CompositionRenderer::CompositionSurface::Presentation::display);
	addAndMakeVisible(*surface);
	surface->setWantsKeyboardFocus(false);
	surface->setInterceptsMouseClicks(false, false);

	// Exclusive destination: only layers routed to this module's routeId.
	if (module != nullptr)
	{
		surface->outputFilter = module->routeId;
		surface->lockOutputFilter = true;
	}

	updateSettings();
	updateEditInteraction();

	// Present frames as the shared composition context produces them.
	surface->showGL();
}

VideoMonitorOutWindow::~VideoMonitorOutWindow()
{
	stopPresentation();
	removeChildComponent(surface.get());
	removeFromDesktop();
	surface.reset();
}

void VideoMonitorOutWindow::stopPresentation()
{
	if (surface != nullptr)
		surface->hideGL();
}

void VideoMonitorOutWindow::updateSettings()
{
	if (surface == nullptr || module == nullptr) return;
	if (module->testCard == nullptr || module->cornerCorrection == nullptr) return;

	CompositionRenderer::SceneSettings scene;
	scene.blackBackground = true;
	module->applyOutputLookTo(scene);
	updateMonitorResolution(scene);
	surface->setSceneSettings(scene);
	updateEditInteraction();
	repaint();
}

void VideoMonitorOutWindow::updateEditInteraction()
{
	if (dragHandle >= 0 && (dragIsMesh != isEditingMesh() || dragHandleCount != handleCount()
		|| (dragIsMesh && dragMeshColumns != module->meshCols->intValue())))
		dragHandle = -1;
}

void VideoMonitorOutWindow::updateMonitorResolution(CompositionRenderer::SceneSettings& scene) const
{
	// The window covers the monitor in JUCE logical units, but the card has to
	// print the real pixel resolution the monitor is driven at, so ask the
	// display for its physical bounds.
	const int index = module->monitor != nullptr ? (int) module->monitor->getValueData() : -1;
	if (index < 0) return;

	const Array<Displays::Display>& displays = Desktop::getInstance().getDisplays().displays;
	if (index >= displays.size()) return;

	Displays::Display d = displays[index];
	d.totalArea = Desktop::getInstance().getDisplays().logicalToPhysical (d.totalArea, &d);

	scene.testCardMonitorWidth = d.totalArea.getWidth();
	scene.testCardMonitorHeight = d.totalArea.getHeight();
}

void VideoMonitorOutWindow::resized()
{
	if (surface != nullptr)
		surface->setBounds(getLocalBounds());
}

bool VideoMonitorOutWindow::isEditingMesh() const
{
	return module != nullptr && module->editMesh != nullptr && module->editMesh->boolValue()
		&& module->meshWarp != nullptr && module->meshWarp->boolValue();
}

int VideoMonitorOutWindow::handleCount() const
{
	if (module == nullptr) return 0;
	if (isEditingMesh())
	{
		const int cols = module->meshCols != nullptr ? module->meshCols->intValue() : 4;
		const int rows = module->meshRows != nullptr ? module->meshRows->intValue() : 4;
		return (cols + 1) * (rows + 1);
	}
	if (module->editCorners != nullptr && module->editCorners->boolValue()
		&& module->cornerCorrection != nullptr && module->cornerCorrection->boolValue())
		return 4;
	return 0;
}

Point<float> VideoMonitorOutWindow::handlePositionNorm(int handleIndex) const
{
	if (module == nullptr || handleIndex < 0) return {};

	if (isEditingMesh())
	{
		module->ensureMeshInitialized();
		const int idx = handleIndex * 2;
		return { module->meshPoints[idx], module->meshPoints[idx + 1] };
	}

	switch (handleIndex)
	{
		case 0: return { module->cornerTLX->floatValue() / 100.0f, module->cornerTLY->floatValue() / 100.0f };
		case 1: return { module->cornerTRX->floatValue() / 100.0f, module->cornerTRY->floatValue() / 100.0f };
		case 2: return { module->cornerBRX->floatValue() / 100.0f, module->cornerBRY->floatValue() / 100.0f };
		case 3: return { module->cornerBLX->floatValue() / 100.0f, module->cornerBLY->floatValue() / 100.0f };
		default: break;
	}
	return {};
}

Point<float> VideoMonitorOutWindow::handleDisplayPos(int handleIndex) const
{
	// Keep off-screen points accessible at the border, but do not inset points
	// that are on screen. JUCE clips the outside half of an edge handle.
	const Point<float> n = handlePositionNorm(handleIndex);
	return {
		jlimit(0.0f, 1.0f, n.x) * lastHandlePixel(getWidth()),
		jlimit(0.0f, 1.0f, n.y) * lastHandlePixel(getHeight())
	};
}

int VideoMonitorOutWindow::hitTestHandle(Point<float> localPos) const
{
	const int count = handleCount();
	if (count <= 0 || getWidth() <= 0 || getHeight() <= 0) return -1;

	int best = -1;
	float bestDist = kHandleHitRadius;
	for (int i = 0; i < count; ++i)
	{
		const float d = handleDisplayPos(i).getDistanceFrom(localPos);
		if (d <= bestDist)
		{
			bestDist = d;
			best = i;
		}
	}
	return best;
}

void VideoMonitorOutWindow::applyHandleDrag(int handleIndex, Point<float> localPos)
{
	if (!isPositiveAndBelow(handleIndex, handleCount()) || getWidth() <= 0 || getHeight() <= 0) return;

	const float nx = dragHandleCoordinate(dragStartPosition.x, dragStartPoint.x, localPos.x, getWidth());
	const float ny = dragHandleCoordinate(dragStartPosition.y, dragStartPoint.y, localPos.y, getHeight());

	if (isEditingMesh())
	{
		module->ensureMeshInitialized();
		const int idx = handleIndex * 2;
		module->meshPoints[idx] = nx;
		module->meshPoints[idx + 1] = ny;
		module->meshPointsValid = true;

		// Keep the four corner parameters in sync when a corner mesh point moves.
		const int cols = module->meshCols->intValue();
		const int rows = module->meshRows->intValue();
		const int x = handleIndex % (cols + 1);
		const int y = handleIndex / (cols + 1);
		if (x == 0 && y == 0) { module->cornerTLX->setValue(nx * 100.0f); module->cornerTLY->setValue(ny * 100.0f); }
		else if (x == cols && y == 0) { module->cornerTRX->setValue(nx * 100.0f); module->cornerTRY->setValue(ny * 100.0f); }
		else if (x == cols && y == rows) { module->cornerBRX->setValue(nx * 100.0f); module->cornerBRY->setValue(ny * 100.0f); }
		else if (x == 0 && y == rows) { module->cornerBLX->setValue(nx * 100.0f); module->cornerBLY->setValue(ny * 100.0f); }

		updateSettings();
		return;
	}

	switch (handleIndex)
	{
		case 0: module->cornerTLX->setValue(nx * 100.0f); module->cornerTLY->setValue(ny * 100.0f); break;
		case 1: module->cornerTRX->setValue(nx * 100.0f); module->cornerTRY->setValue(ny * 100.0f); break;
		case 2: module->cornerBRX->setValue(nx * 100.0f); module->cornerBRY->setValue(ny * 100.0f); break;
		case 3: module->cornerBLX->setValue(nx * 100.0f); module->cornerBLY->setValue(ny * 100.0f); break;
		default: break;
	}
	module->syncCornersIntoMeshBoundary();
	updateSettings();
}

void VideoMonitorOutWindow::paintOverChildren(Graphics& g)
{
	const int count = handleCount();
	if (count <= 0) return;

	for (int i = 0; i < count; ++i)
	{
		const Point<float> p = handleDisplayPos(i);
		const bool active = (i == dragHandle);
		g.setColour(active ? Colours::yellow : Colours::white.withAlpha(0.9f));
		g.fillEllipse(p.x - 6.0f, p.y - 6.0f, 12.0f, 12.0f);
		g.setColour(Colours::black.withAlpha(0.8f));
		g.drawEllipse(p.x - 6.0f, p.y - 6.0f, 12.0f, 12.0f, 1.5f);
	}

	// Outline between corner handles when editing corners.
	if (module != nullptr && module->editCorners != nullptr && module->editCorners->boolValue()
		&& !isEditingMesh())
	{
		Path p;
		for (int i = 0; i < 4; ++i)
		{
			const Point<float> pt = handleDisplayPos(i);
			if (i == 0) p.startNewSubPath(pt);
			else p.lineTo(pt);
		}
		p.closeSubPath();
		g.setColour(Colours::yellow.withAlpha(0.55f));
		g.strokePath(p, PathStrokeType(1.5f));
	}
}

void VideoMonitorOutWindow::mouseDown(const MouseEvent& e)
{
	dragHandle = hitTestHandle(e.position);
	if (dragHandle >= 0)
	{
		dragStartPoint = e.position;
		dragStartPosition = handlePositionNorm(dragHandle);
		dragIsMesh = isEditingMesh();
		dragHandleCount = handleCount();
		dragMeshColumns = dragIsMesh ? module->meshCols->intValue() : 0;
	}
	repaint();
}

void VideoMonitorOutWindow::mouseDrag(const MouseEvent& e)
{
	if (dragHandle < 0) return;
	applyHandleDrag(dragHandle, e.position);
	repaint();
}

void VideoMonitorOutWindow::mouseUp(const MouseEvent&)
{
	dragHandle = -1;
	repaint();
}

bool VideoMonitorOutWindow::keyPressed(const KeyPress& key)
{
	if (key != KeyPress::escapeKey) return false;

	// Changing Monitor destroys this window. Let key dispatch finish first.
	MessageManager::callAsync([safeWindow = Component::SafePointer<VideoMonitorOutWindow>(this)]
		{
			if (safeWindow != nullptr && safeWindow->module != nullptr)
				safeWindow->module->closeVideoOutputWindow();
		});
	return true;
}

// =============================================================================
// VideoMonitorOutModule
// =============================================================================

VideoMonitorOutModule::VideoMonitorOutModule() :
	Module(getTypeString())
{
	setupIOConfiguration(false, false);
	hideScripts();
	routeId = VideoRouteId::allocate();

	monitor = moduleParams.addEnumParameter("Monitor", "The monitor the output window appears on. None closes the output window.");
	monitor->addOption("None", -1);
	updateMonitorOptions();

	testCard = moduleParams.addBoolParameter("Test Card", "Show the generative test card on top of the output", false);

	featherEnabled = moduleParams.addBoolParameter("Enable Edge Feather", "Fade the edges of the output to black, for projector edge blending", false);
	featherAmount = moduleParams.addFloatParameter("Feather Amount", "How strong the edge fade is, 0 = nothing, 1 = fully black at the very edge", 1, 0, 1);

	featherLeft = moduleParams.addFloatParameter("Feather Left", "Fade width on the left edge, in percentage of screen width", 0, 0, 50);
	featherRight = moduleParams.addFloatParameter("Feather Right", "Fade width on the right edge, in percentage of screen width", 0, 0, 50);
	featherTop = moduleParams.addFloatParameter("Feather Top", "Fade width on the top edge, in percentage of screen height", 0, 0, 50);
	featherBottom = moduleParams.addFloatParameter("Feather Bottom", "Fade width on the bottom edge, in percentage of screen height", 0, 0, 50);

	cornerCorrection = moduleParams.addBoolParameter("Corner Correction", "Warp the output with four movable corners (keystone / mapping)", false);
	cornerTLX = addCornerParam(moduleParams, "Corner TL X", 0.0f);
	cornerTLY = addCornerParam(moduleParams, "Corner TL Y", 0.0f);
	cornerTRX = addCornerParam(moduleParams, "Corner TR X", 100.0f);
	cornerTRY = addCornerParam(moduleParams, "Corner TR Y", 0.0f);
	cornerBRX = addCornerParam(moduleParams, "Corner BR X", 100.0f);
	cornerBRY = addCornerParam(moduleParams, "Corner BR Y", 100.0f);
	cornerBLX = addCornerParam(moduleParams, "Corner BL X", 0.0f);
	cornerBLY = addCornerParam(moduleParams, "Corner BL Y", 100.0f);
	editCorners = moduleParams.addBoolParameter("Edit Corners", "Show draggable corner handles on the output window", false);
	resetCorners = moduleParams.addTrigger("Reset Corners", "Reset the four corners to the full output rectangle");

	meshWarp = moduleParams.addBoolParameter("Mesh Warp", "Use a denser control mesh for soft output mapping", false);
	meshWarpMode = moduleParams.addEnumParameter("Mesh Warp Mode", "How the control mesh is interpolated across the output. Bezier is smooth (Catmull-Rom); Linear is faceted bilinear cells.");
	meshWarpMode->addOption("Bezier", (int) CompositionRenderer::SceneSettings::MeshWarpMode::Bezier);
	meshWarpMode->addOption("Linear", (int) CompositionRenderer::SceneSettings::MeshWarpMode::Linear);
	meshCols = moduleParams.addIntParameter("Mesh Columns", "Horizontal mesh subdivisions", 4, 2, CompositionRenderer::SceneSettings::kMaxMeshDiv);
	meshRows = moduleParams.addIntParameter("Mesh Rows", "Vertical mesh subdivisions", 4, 2, CompositionRenderer::SceneSettings::kMaxMeshDiv);
	editMesh = moduleParams.addBoolParameter("Edit Mesh", "Show draggable mesh handles on the output window", false);
	resetMesh = moduleParams.addTrigger("Reset Mesh", "Rebuild the mesh from the current four corners");

#if JUCE_WINDOWS
	// Keep the global Ctrl+Shift+M recovery shortcut for unfocused outputs.
	KeyboardHooker::getInstance()->addListener(this);
#endif

	updateWindow();
}

VideoMonitorOutModule::~VideoMonitorOutModule()
{
#if JUCE_WINDOWS
	if (KeyboardHooker::getInstanceWithoutCreating() != nullptr)
		KeyboardHooker::getInstance()->removeListener(this);
#endif

	destroyWindow();
}

void VideoMonitorOutModule::updateMonitorOptions()
{
	String currentKey = monitor->getValueKey();
	var currentData = monitor->getValueData();
	const int previousIndex = currentKey == "none" ? -1 : (int) currentData;

	monitor->clearOptions();
	monitor->addOption("None", -1);

	const Array<Displays::Display>& displays = Desktop::getInstance().getDisplays().displays;
	for (int i = 0; i < displays.size(); ++i)
	{
		const Displays::Display& d = displays[i];
		String label = (d.isMain ? "Main Monitor " : "Monitor ") + String(i + 1) + " - " + String(d.totalArea.getWidth()) + "x" + String(d.totalArea.getHeight());
		monitor->addOption(label, i);
	}

	if (previousIndex >= 0 && previousIndex < displays.size())
		monitor->setValueWithData(previousIndex);
	else
		monitor->setValueWithData(-1);
}

void VideoMonitorOutModule::updateWindow()
{
	if (auto* mm = MessageManager::getInstanceWithoutCreating(); mm != nullptr && !mm->isThisTheMessageThread())
	{
		MessageManager::callAsync([moduleRef = WeakReference<Inspectable>(this)]
		{
			if (auto* module = dynamic_cast<VideoMonitorOutModule*>(moduleRef.get()))
				module->updateWindow();
		});
		return;
	}

	// The module is not fully constructed yet: clearOptions() inside
	// updateMonitorOptions() fires synchronous feedback that reaches this
	// function before testCard and the feather parameters exist. Creating the
	// window then would dereference them while null. An empty monitor key also
	// reads as (int)var() == 0 which must not equal monitor 0.
	if (monitor == nullptr || testCard == nullptr || featherEnabled == nullptr
		|| featherAmount == nullptr || featherLeft == nullptr || featherRight == nullptr
		|| featherTop == nullptr || featherBottom == nullptr
		|| cornerCorrection == nullptr || meshWarp == nullptr)
		return;

	const bool shouldShow = enabled->boolValue() && monitor->getValueKey().isNotEmpty() && (int) monitor->getValueData() >= 0;

	if (shouldShow)
	{
		const String monitorKey = monitor->getValueKey();
		const int displayIndex = (int) monitor->getValueData();
		const Array<Displays::Display>& displays = Desktop::getInstance().getDisplays().displays;
		if (monitorKey.isEmpty() || displayIndex < 0 || displayIndex >= displays.size()) return;

		if (window == nullptr)
		{
			VideoMonitorOutWindow* w = new VideoMonitorOutWindow(this);
			window.reset(w);

			w->addToDesktop(0);
			w->setAlwaysOnTop(true);
		}

		window->setBounds(displays[displayIndex].totalArea);
		window->setVisible(true);
		// Hide the macOS menu bar and Dock while projecting so the top of the
		// output (and edit handles) are not covered.
		Desktop::getInstance().setKioskModeComponent(window.get(), false);
		if (displays[displayIndex].isMain)
			window->grabKeyboardFocus();
		window->updateSettings();
	}
	else
		destroyWindow();
}

void VideoMonitorOutModule::destroyWindow()
{
	if (window == nullptr) return;
	window->stopPresentation();
	if (Desktop::getInstance().getKioskModeComponent() == window.get())
		Desktop::getInstance().setKioskModeComponent(nullptr);
	window.reset();
}

void VideoMonitorOutModule::closeVideoOutputWindow()
{
	monitor->setValueWithData(-1);
}

void VideoMonitorOutModule::resetCornerParams()
{
	if (cornerTLX == nullptr) return;
	cornerTLX->setValue(0.0f);
	cornerTLY->setValue(0.0f);
	cornerTRX->setValue(100.0f);
	cornerTRY->setValue(0.0f);
	cornerBRX->setValue(100.0f);
	cornerBRY->setValue(100.0f);
	cornerBLX->setValue(0.0f);
	cornerBLY->setValue(100.0f);
	resetMeshPoints();
}

void VideoMonitorOutModule::resetMeshPoints()
{
	CompositionRenderer::SceneSettings tmp;
	tmp.cornerTL[0] = cornerTLX->floatValue() / 100.0f;
	tmp.cornerTL[1] = cornerTLY->floatValue() / 100.0f;
	tmp.cornerTR[0] = cornerTRX->floatValue() / 100.0f;
	tmp.cornerTR[1] = cornerTRY->floatValue() / 100.0f;
	tmp.cornerBR[0] = cornerBRX->floatValue() / 100.0f;
	tmp.cornerBR[1] = cornerBRY->floatValue() / 100.0f;
	tmp.cornerBL[0] = cornerBLX->floatValue() / 100.0f;
	tmp.cornerBL[1] = cornerBLY->floatValue() / 100.0f;
	tmp.meshCols = meshCols != nullptr ? meshCols->intValue() : 4;
	tmp.meshRows = meshRows != nullptr ? meshRows->intValue() : 4;
	tmp.initMeshFromCorners();
	std::memcpy(meshPoints, tmp.meshPoints, sizeof(meshPoints));
	meshPointsValid = true;
	if (window != nullptr) window->updateSettings();
}

void VideoMonitorOutModule::ensureMeshInitialized()
{
	if (meshPointsValid) return;
	resetMeshPoints();
}

void VideoMonitorOutModule::syncCornersIntoMeshBoundary()
{
	if (!meshPointsValid || meshCols == nullptr || meshRows == nullptr) return;
	const int cols = meshCols->intValue();
	const int rows = meshRows->intValue();
	auto setPt = [&](int x, int y, float nx, float ny)
	{
		const int idx = (y * (cols + 1) + x) * 2;
		meshPoints[idx] = nx;
		meshPoints[idx + 1] = ny;
	};
	setPt(0, 0, cornerTLX->floatValue() / 100.0f, cornerTLY->floatValue() / 100.0f);
	setPt(cols, 0, cornerTRX->floatValue() / 100.0f, cornerTRY->floatValue() / 100.0f);
	setPt(cols, rows, cornerBRX->floatValue() / 100.0f, cornerBRY->floatValue() / 100.0f);
	setPt(0, rows, cornerBLX->floatValue() / 100.0f, cornerBLY->floatValue() / 100.0f);
}

bool VideoMonitorOutModule::getOutputSize(int& width, int& height) const
{
	width = 0;
	height = 0;

	if (window != nullptr && window->isShowing())
	{
		width = jmax(1, window->getWidth());
		height = jmax(1, window->getHeight());
		return true;
	}

	const Array<Displays::Display>& displays = Desktop::getInstance().getDisplays().displays;
	if (displays.isEmpty()) return false;

	int index = -1;
	if (monitor != nullptr)
	{
		const String key = monitor->getValueKey();
		if (key.isNotEmpty() && key != "none")
			index = (int) monitor->getValueData();
	}

	if (! isPositiveAndBelow(index, displays.size()))
	{
		index = 0;
		for (int i = 0; i < displays.size(); ++i)
			if (displays[i].isMain) { index = i; break; }
	}

	const Rectangle<int> area = displays[index].totalArea;
	width = jmax(1, area.getWidth());
	height = jmax(1, area.getHeight());
	return true;
}

void VideoMonitorOutModule::applyOutputLookTo(CompositionRenderer::SceneSettings& s) const
{
	if (testCard == nullptr || featherEnabled == nullptr || cornerCorrection == nullptr || meshWarp == nullptr)
		return;

	s.testCard = testCard->boolValue();
	s.featherEnabled = featherEnabled->boolValue();
	s.featherAmount = featherAmount->floatValue();
	s.featherLeft = featherLeft->floatValue();
	s.featherRight = featherRight->floatValue();
	s.featherTop = featherTop->floatValue();
	s.featherBottom = featherBottom->floatValue();

	s.cornerCorrection = cornerCorrection->boolValue();
	s.cornerTL[0] = cornerTLX->floatValue() / 100.0f;
	s.cornerTL[1] = cornerTLY->floatValue() / 100.0f;
	s.cornerTR[0] = cornerTRX->floatValue() / 100.0f;
	s.cornerTR[1] = cornerTRY->floatValue() / 100.0f;
	s.cornerBR[0] = cornerBRX->floatValue() / 100.0f;
	s.cornerBR[1] = cornerBRY->floatValue() / 100.0f;
	s.cornerBL[0] = cornerBLX->floatValue() / 100.0f;
	s.cornerBL[1] = cornerBLY->floatValue() / 100.0f;

	s.meshWarp = meshWarp->boolValue();
	s.meshWarpMode = meshWarpMode != nullptr
		? (CompositionRenderer::SceneSettings::MeshWarpMode) (int) meshWarpMode->getValueData()
		: CompositionRenderer::SceneSettings::MeshWarpMode::Bezier;
	s.meshCols = meshCols != nullptr ? meshCols->intValue() : 4;
	s.meshRows = meshRows != nullptr ? meshRows->intValue() : 4;
	if (meshPointsValid)
	{
		const int n = (s.meshCols + 1) * (s.meshRows + 1) * 2;
		std::memcpy(s.meshPoints, meshPoints, (size_t) n * sizeof(float));
		s.meshPointsValid = true;
	}
	else
	{
		s.initMeshFromCorners();
	}
}

void VideoMonitorOutModule::onWarpParamChanged()
{
	if (window != nullptr)
		window->updateSettings();
}

#if JUCE_WINDOWS
void VideoMonitorOutModule::keyChanged(int keyCode, bool pressed)
{
	if (!pressed || keyCode != VK_KEY_M) return;

	// Ctrl+Shift+M. The hook only reports the key itself, so read the modifiers
	// directly : GetAsyncKeyState is global, unlike GetKeyState which reflects
	// the calling thread's message queue and is unreliable from the hook thread.
	if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) == 0) return;
	if ((GetAsyncKeyState(VK_SHIFT) & 0x8000) == 0) return;

	if (window == nullptr) return;

	if (!MessageManager::getInstance()->isThisTheMessageThread())
	{
		WeakReference<Inspectable> moduleRef(this);
		MessageManager::getInstance()->callAsync([moduleRef]()
			{
				if (VideoMonitorOutModule* module = dynamic_cast<VideoMonitorOutModule*>(moduleRef.get()))
					module->closeVideoOutputWindow();
			}
		);
		return;
	}

	closeVideoOutputWindow();
}
#endif

void VideoMonitorOutModule::onContainerParameterChangedInternal(Parameter* p)
{
	Module::onContainerParameterChangedInternal(p);

	if (p == enabled)
		updateWindow();
}

void VideoMonitorOutModule::onControllableFeedbackUpdateInternal(ControllableContainer* cc, Controllable* c)
{
	Module::onControllableFeedbackUpdateInternal(cc, c);

	// Parameters living inside moduleParams (like Monitor) reach this callback as
	// controllable feedback, not as an onContainerParameterChanged.
	if (c == monitor)
	{
		updateWindow();
	}
	else if (c == testCard || c == featherEnabled || c == featherAmount
		|| c == featherLeft || c == featherRight || c == featherTop || c == featherBottom
		|| c == cornerCorrection || c == cornerTLX || c == cornerTLY || c == cornerTRX || c == cornerTRY
		|| c == cornerBRX || c == cornerBRY || c == cornerBLX || c == cornerBLY
		|| c == editCorners || c == meshWarp || c == meshWarpMode || c == meshCols || c == meshRows || c == editMesh)
	{
		if (c == meshCols || c == meshRows)
			resetMeshPoints();
		else if (c == cornerTLX || c == cornerTLY || c == cornerTRX || c == cornerTRY
			|| c == cornerBRX || c == cornerBRY || c == cornerBLX || c == cornerBLY)
			syncCornersIntoMeshBoundary();

		onWarpParamChanged();
	}
	else if (c == resetCorners)
	{
		resetCornerParams();
		onWarpParamChanged();
	}
	else if (c == resetMesh)
	{
		resetMeshPoints();
		onWarpParamChanged();
	}
}

void VideoMonitorOutModule::clearItem()
{
	destroyWindow();
	Module::clearItem();
}

var VideoMonitorOutModule::getJSONData(bool includeNonOverriden)
{
	var data = Module::getJSONData(includeNonOverriden);
	if (meshPointsValid && meshCols != nullptr && meshRows != nullptr)
	{
		var points;
		const int n = (meshCols->intValue() + 1) * (meshRows->intValue() + 1) * 2;
		for (int i = 0; i < n; ++i)
			points.append(meshPoints[i]);
		data.getDynamicObject()->setProperty("meshPoints", points);
	}
	return data;
}

void VideoMonitorOutModule::loadJSONDataItemInternal(var data)
{
	Module::loadJSONDataItemInternal(data);

	meshPointsValid = false;
	if (data.hasProperty("meshPoints"))
	{
		Array<var>* arr = data.getProperty("meshPoints", var()).getArray();
		if (arr != nullptr && meshCols != nullptr && meshRows != nullptr)
		{
			const int expected = (meshCols->intValue() + 1) * (meshRows->intValue() + 1) * 2;
			if (arr->size() >= expected)
			{
				for (int i = 0; i < expected; ++i)
					meshPoints[i] = (float) arr->getUnchecked(i);
				meshPointsValid = true;
			}
		}
	}

	if (!meshPointsValid)
		resetMeshPoints();

	if (window != nullptr)
		window->updateSettings();
}
