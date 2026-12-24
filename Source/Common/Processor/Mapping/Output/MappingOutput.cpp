/*
  ==============================================================================

    MappingOutput.cpp
    Created: 28 Oct 2016 8:12:01pm
    Author:  bkupe

  ==============================================================================
*/

#include "Common/Processor/ProcessorIncludes.h"

MappingOutput::MappingOutput(Multiplex * multiplex) :
	BaseCommandHandler("MappingOutput",CommandContext::MAPPING, nullptr, multiplex),
	forceDisabled(false)
{
	isSelectable = false;
}

MappingOutput::~MappingOutput()
{
}

void MappingOutput::setForceDisabled(bool value)
{
	forceDisabled = value;
}

void MappingOutput::setOutParams(Array<WeakReference<Parameter>> mOutParams, int multiplexIndex)
{
	outParams.ensureStorageAllocated(multiplexIndex + 1);
	outParams.set(multiplexIndex, mOutParams);
}

void MappingOutput::updateCommandOutParams()
{
	if (command == nullptr) return;

	const auto params = outParams[0];
	// Keep the current link names and indices while the mapping replaces its parameters.
	for (const auto& param : params)
		if (param == nullptr) return;

	command->setInputNamesFromParams(params);
	if (auto* first = params[0].get()) command->setMappingValueType(first->type);
}

void MappingOutput::setCommand(CommandDefinition * cd)
{
	BaseCommandHandler::setCommand(cd);
	if (command != nullptr && command->context == CommandContext::MAPPING)
	{
		updateCommandOutParams();
	}
}

void MappingOutput::setValue(var value, int multiplexIndex)
{
	if (!enabled->boolValue() || forceDisabled) return;
	if(command != nullptr) command->setValue(value, multiplexIndex);
}
