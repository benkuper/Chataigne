/*
  ==============================================================================

	VideoAudioProcessor.cpp
	Ported from MapGyver. Pushes decoded PCM from the mpv named pipe into a
	JUCE audio FIFO which the host audio graph pulls every block.

  ==============================================================================
*/

#include "TimeMachine/TimeMachineIncludes.h"
#include "VideoAudioProcessor.h"
#include "MPVPlayer.h"
#include <limits>

VideoAudioProcessor::VideoAudioProcessor(MPVPlayer* player) :
	player(player)
{
}

VideoAudioProcessor::~VideoAudioProcessor()
{
	player = nullptr;
	setFifo(nullptr);
}

int VideoAudioProcessor::onAudioPlay(const void* data, unsigned int count, int64_t /*pts*/)
{
	auto localFifo = getFifo();
	if (localFifo == nullptr || count == 0) return 0;

	const int written = localFifo->pushData(data, (int)count);
	// Start playback as soon as any audio arrives — a high threshold left the
	// output muted except for brief chirps when the FIFO was flushed/rebuilt.
	if (written > 0 && isBuffering.load(std::memory_order_relaxed))
		isBuffering.store(false, std::memory_order_release);
	return written;
}

void VideoAudioProcessor::onAudioFlush(int64_t /*pts*/)
{
	if (auto localFifo = getFifo())
		localFifo->clear();
	isBuffering.store(true, std::memory_order_release);
}

int VideoAudioProcessor::getFreeFrames()
{
	if (auto localFifo = getFifo())
		return localFifo->getFreeFrames();
	// No FIFO yet (between graph rebuilds): do not block the pipe reader.
	return std::numeric_limits<int>::max() / 4;
}

int VideoAudioProcessor::getFramesAvailable()
{
	if (auto localFifo = getFifo())
		return localFifo->getFramesAvailable();
	return 0;
}

void VideoAudioProcessor::processBlock(AudioBuffer<float>& buffer, MidiBuffer& /*midiMessages*/)
{
	auto localFifo = getFifo();
	if (localFifo == nullptr || buffer.getNumChannels() == 0)
	{
		buffer.clear();
		return;
	}

	if (isBuffering.load(std::memory_order_acquire))
	{
		if (localFifo->getFramesAvailable() >= bufferThreshold.load(std::memory_order_relaxed))
			isBuffering.store(false, std::memory_order_release);
		else
		{
			buffer.clear();
			return;
		}
	}

	localFifo->pullData(buffer, buffer.getNumSamples());
}

const String VideoAudioProcessor::getName() const
{
	return "MPV Audio Processor";
}

void VideoAudioProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
	const int numChannels = jmax(1, getTotalNumOutputChannels());
	// Large jitter buffer (MapGyver uses ~10s). Absorbs mpv pipe bursts without
	// needing wall-clock pacing against the device clock.
	const int fifoFrames = juce::jmax(samplesPerBlock * 64, (int)(sampleRate * 5.0));
	setFifo(std::make_shared<AudioFIFO>(numChannels, fifoFrames));
	bufferThreshold.store(juce::jmax(samplesPerBlock * 4, (int)(sampleRate * 0.08)), std::memory_order_relaxed);
	isBuffering.store(true, std::memory_order_release);
}

void VideoAudioProcessor::releaseResources()
{
	setFifo(nullptr);
	isBuffering.store(true, std::memory_order_release);
}

// ==============================================================================

int AudioFIFO::pushData(const void* data, int totalSamples)
{
	const float* inputData = static_cast<const float*>(data);
	const int numFrames = totalSamples;
	if (numFrames == 0) return 0;

	const auto localReadPos = readPos.load(std::memory_order_acquire);
	const auto localWritePos = writePos.load(std::memory_order_relaxed);

	const int availableSpace = (localReadPos - localWritePos - 1 + bufferSize) % bufferSize;
	const int framesToWrite = std::min(numFrames, availableSpace);
	if (framesToWrite <= 0) return 0;

	for (int ch = 0; ch < channels; ++ch)
	{
		float* dst = fifoBuffer.getWritePointer(ch);
		if (localWritePos + framesToWrite > bufferSize)
		{
			const int framesToEnd = bufferSize - localWritePos;
			const int framesFromStart = framesToWrite - framesToEnd;
			for (int i = 0; i < framesToEnd; ++i)
				dst[localWritePos + i] = inputData[i * channels + ch];
			for (int i = 0; i < framesFromStart; ++i)
				dst[i] = inputData[(i + framesToEnd) * channels + ch];
		}
		else
		{
			for (int i = 0; i < framesToWrite; ++i)
				dst[localWritePos + i] = inputData[i * channels + ch];
		}
	}
	writePos.store((localWritePos + framesToWrite) % bufferSize, std::memory_order_release);
	return framesToWrite;
}

void AudioFIFO::pullData(AudioBuffer<float>& buffer, int numSamples)
{
	const int framesRequested = numSamples;
	const auto localWritePos = writePos.load(std::memory_order_acquire);
	const auto localReadPos = readPos.load(std::memory_order_relaxed);

	const int dataAvailable = (localWritePos - localReadPos + bufferSize) % bufferSize;
	const int framesToPull = std::min(dataAvailable, framesRequested);

	if (framesToPull == 0)
	{
		buffer.clear();
		return;
	}

	for (int ch = 0; ch < channels; ++ch)
	{
		if (ch >= buffer.getNumChannels()) break;

		if (localReadPos + framesToPull > bufferSize)
		{
			const int framesToEnd = bufferSize - localReadPos;
			const int framesFromStart = framesToPull - framesToEnd;
			buffer.copyFrom(ch, 0, fifoBuffer, ch, localReadPos, framesToEnd);
			buffer.copyFrom(ch, framesToEnd, fifoBuffer, ch, 0, framesFromStart);
		}
		else
		{
			buffer.copyFrom(ch, 0, fifoBuffer, ch, localReadPos, framesToPull);
		}
	}

	readPos.store((localReadPos + framesToPull) % bufferSize, std::memory_order_release);

	if (framesToPull < framesRequested)
		buffer.clear(framesToPull, framesRequested - framesToPull);
}
