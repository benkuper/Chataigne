#pragma once

namespace PixLite { struct Session; }

class PixLiteModule final : public Module, private Timer, private EngineListener
{
public:
	PixLiteModule();
	~PixLiteModule() override;
	static PixLiteModule* create() { return new PixLiteModule(); }
	String getDefaultTypeString() const override { return "PixLite Mk3 (Native)"; }
	void clearItem() override;

private:
	CriticalSection gate;
	std::unique_ptr<PixLite::Session> session;
	StringParameter* address;
	StringParameter* media;
	Array<Trigger*> actions;
	StringParameter* result;
	StringParameter* mode;
	FloatParameter* temperature;
	FloatParameter* cpu;
	BoolParameter* valid;

	void timerCallback() override;
	std::atomic<unsigned> revision { 1 };
	int pending = -1;
	bool busy = false;
	unsigned activeRevision = 0;
	String activeAddress, uncertainAddress;
	double triggered = 0;
	bool canTrigger() const;
	void invalidate();
	void startLoadFile() override { invalidate(); }
	void publish(const String&, const PixLite::Session*, unsigned);
	void onContainerParameterChangedInternal(Parameter*) override;
	void onControllableFeedbackUpdateInternal(ControllableContainer*, Controllable*) override;
};
