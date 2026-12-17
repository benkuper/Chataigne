/*
  ==============================================================================

    FFTAnalyzerManager.h
    Created: 14 May 2019 4:08:37pm
    Author:  bkupe

  ==============================================================================
*/

#pragma once

#include <atomic>

class FFTAnalyzerManager :
	public BaseManager<FFTAnalyzer>
{
public:
	FFTAnalyzerManager();
	~FFTAnalyzerManager();


	FloatParameter* minDB;
	FloatParameter* maxDB;
	EnumParameter* source;

	bool isOutputSource();

	void setAnalysisSampleRate(float rate) { analysisSampleRate.store(rate, std::memory_order_relaxed); }
	float getAnalysisSampleRate() const { return analysisSampleRate.load(std::memory_order_relaxed); }


	//FFT
	enum
	{
		fftOrder = 11,            // [1]
		fftSize = 1 << fftOrder, // [2]
		scopeSize = 256            // [3]
	};

	void process(const float* samples, int numSamples);
	void copyScopeData(float* scopeData, int maxSize = scopeSize) const;


	DECLARE_ASYNC_EVENT(FFTAnalyzerManager, FFTAnalyzer, fft, ENUM_LIST(DATA_UPDATED), EVENT_INSPECTABLE_CHECK)
private:
	dsp::FFT forwardFFT;                  // [4]
	dsp::WindowingFunction<float> window; // [5]
	float fifo[fftSize];                 // [6]
	float fftData[2 * fftSize];          // [7]
	int fifoIndex = 0;                    // [8]
	bool nextFFTBlockReady = false;       // [9]
	float scopeData[scopeSize];          // [10]
	CriticalSection scopeDataMutex;
	std::atomic<float> analysisSampleRate { 0.f };

	void pushNextSampleIntoFifo(float sample);

	InspectableEditor* getEditorInternal(bool isRoot, Array<Inspectable*> inspectables = Array<Inspectable*>()) override;

	//SCRIPT
	static var getFFTDataFromScript(const var::NativeFunctionArgs& a);
};
