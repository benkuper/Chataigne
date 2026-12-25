/*
  ==============================================================================

    VideoInputPlayerEngine.h

    VideoPlayerEngine adapter that renders the latest BGRA frame of a
    VideoInputModule into the CompositionRenderer's layer FBO.

  ==============================================================================
*/

#pragma once

#include "juce_timeline/timeline/Sequence/Layer/layers/video/VideoPlayerEngine.h"
#include "VideoInputModule.h"

class VideoInputPlayerEngine :
	public VideoPlayerEngine
{
public:
	VideoInputPlayerEngine() = default;
	~VideoInputPlayerEngine() override;

	void setModule(VideoInputModule* module);
	VideoInputModule* getModule() const;

	bool load(const juce::String& filePath, double startTime = 0.0) override;
	void unload() override;

	bool isFileLoaded() const override { return loaded; }
	juce::String getFilePath() const override { return filePath; }
	bool isGLInit() const override { return glReady; }

	void play() override { playing = true; }
	void pause() override { playing = false; }
	void stop() override { playing = false; position = 0.0; }
	bool isPlaying() const override { return playing; }

	void setPosition(double pos) override { position = pos; }
	double getPosition() const override { return position; }
	double getDuration() const override { return 0.0; }

	void setPlaySpeed(float) override {}
	float getPlaySpeed() const override { return 1.0f; }
	void setVolume(float) override {}
	float getVolume() const override { return 1.0f; }
	void setLoop(bool) override {}
	bool getLoop() const override { return true; }

	int getVideoWidth() const override;
	int getVideoHeight() const override;
	int getNumChannels() const override { return 0; }

	void setupGL() override;
	void renderGL(juce::OpenGLFrameBuffer& target) override;
	void clearGL() override;

	juce::AudioProcessor* getAudioProcessor() override { return nullptr; }

private:
	juce::WeakReference<ControllableContainer> moduleRef;
	juce::String filePath;
	bool loaded = false;
	bool glReady = false;
	bool playing = false;
	double position = 0.0;

	unsigned int textureId = 0;
	unsigned int readFbo = 0;
	int texW = 0, texH = 0;
	uint64_t uploadedVersion = 0;
	juce::MemoryBlock staging;

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VideoInputPlayerEngine)
};
