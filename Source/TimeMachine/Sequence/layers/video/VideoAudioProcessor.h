/*
  ==============================================================================

	VideoAudioProcessor.h
	Audio FIFO + AudioProcessor that feeds the mpv audio pipe into the host
	audio graph. Ported from MapGyver, adapted to Chataigne's AudioModule.

  ==============================================================================
*/

#pragma once

#include "JuceHeader.h"
#include <memory>

class AudioFIFO
{
public:
	AudioFIFO(int numChannels, int size) :
		channels(numChannels),
		bufferSize(size)
	{
		fifoBuffer.setSize(channels, bufferSize);
		fifoBuffer.clear();
	}

	// Returns how many frames were actually written (may be < totalSamples).
	int pushData(const void* data, int totalSamples);
	void pullData(AudioBuffer<float>& buffer, int numSamples);

	int getFramesAvailable() const
	{
		const auto localWritePos = writePos.load(std::memory_order_acquire);
		const auto localReadPos = readPos.load(std::memory_order_relaxed);
		return (localWritePos - localReadPos + bufferSize) % bufferSize;
	}

	int getFreeFrames() const { return bufferSize - getFramesAvailable() - 1; }
	void clear() { readPos.store(writePos.load(std::memory_order_acquire), std::memory_order_release); }

private:
	int channels;
	int bufferSize;
	AudioBuffer<float> fifoBuffer;

	std::atomic<int> readPos{ 0 };
	std::atomic<int> writePos{ 0 };
};

class MPVPlayer;
class VSTChain;

class VideoAudioProcessor :
	public AudioProcessor
{
public:
	VideoAudioProcessor(MPVPlayer* player);
	~VideoAudioProcessor() override;

	MPVPlayer* player = nullptr;

	std::atomic<bool> isBuffering{ true };
	std::atomic<int> bufferThreshold{ 0 };

	// Returns frames accepted into the Sound Card FIFO (may be less than count).
	int onAudioPlay(const void* data, unsigned int count, int64_t pts);
	void onAudioFlush(int64_t pts);
	int getFreeFrames();
	int getFramesAvailable();

	void processBlock(AudioBuffer<float>& buffer, MidiBuffer& midiMessages) override;

	AudioProcessorEditor* createEditor() override { return nullptr; }
	bool hasEditor() const override { return false; }

	void getStateInformation(MemoryBlock& destData) override {}
	void setStateInformation(const void* data, int sizeInBytes) override {}

	const String getName() const override;
	bool acceptsMidi() const override { return false; }
	bool producesMidi() const override { return false; }
	double getTailLengthSeconds() const override { return 0.0; }
	int getNumPrograms() override { return 1; }
	int getCurrentProgram() override { return 0; }
	void setCurrentProgram(int index) override {}
	const String getProgramName(int index) override { return {}; }
	void changeProgramName(int index, const String& newName) override {}
	void prepareToPlay(double sampleRate, int samplesPerBlock) override;
	void releaseResources() override;
	void setEffectChain(std::shared_ptr<VSTChain> chain);

private:
	CriticalSection effectChainLock;
	std::shared_ptr<VSTChain> effectChain;
	std::shared_ptr<VSTChain> getEffectChain();

	// shared_ptr swap keeps the pipe thread / audio callback safe when
	// AudioModule::updateAudioSetup calls prepareToPlay (e.g. buffer 512→1024).
	mutable juce::CriticalSection fifoPointerLock;
	std::shared_ptr<AudioFIFO> fifo;

	std::shared_ptr<AudioFIFO> getFifo() const
	{
		const juce::ScopedLock lock(fifoPointerLock);
		return fifo;
	}

	void setFifo(std::shared_ptr<AudioFIFO> next)
	{
		const juce::ScopedLock lock(fifoPointerLock);
		fifo = std::move(next);
	}
};
