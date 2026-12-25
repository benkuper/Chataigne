#include "MainIncludes.h"
#include "TimeMachine/TimeMachineIncludes.h"
#include "TimeMachine/Sequence/layers/video/MPVPlayer.h"
#include "TimeMachine/Sequence/layers/video/VideoGLContext.h"
#include "TimeMachine/Sequence/layers/video/ui/CompositionRenderer.h"
#include "Common/Command/BaseCommandHandler.h"
#include "Module/ModuleCommandTester.h"
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>
#include <windows.h>
#undef main

class CrashTestApplication : public OrganicApplication
{
public:
    CrashTestApplication() : OrganicApplication("Crash regression tests", false) {}
    void initialiseInternal(const String&) override {}
};

static void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

static void pumpMessages(int milliseconds)
{
    const double end = Time::getMillisecondCounterHiRes() + milliseconds;
    do
    {
        MSG message;
        while (PeekMessage(&message, nullptr, 0, 0, PM_REMOVE))
        { TranslateMessage(&message); DispatchMessage(&message); }
        Thread::sleep(1);
    } while (Time::getMillisecondCounterHiRes() < end);
}

static void testOSScriptReceivers()
{
    const auto callbacks = { OSModule::launchFileFromScript, OSModule::launchCommandFromScript,
        OSModule::launchProcessFromScript, OSModule::isProcessRunningFromScript, OSModule::getRunningProcessesFromScript };
    const var argument = "chataigne-nonexistent-process-for-test";
    var retained;
    {
        OSModule module;
        retained = module.getScriptObject();
        JavascriptEngine javascript;
        javascript.registerNativeObject("os", retained.getDynamicObject());
        check(javascript.execute("var launch = os.launchCommand; launch('');").wasOk(),
            "a detached OS command can be called from JavaScript safely");
        const auto result = OSModule::isProcessRunningFromScript(var::NativeFunctionArgs(retained, &argument, 1));
        check(result.isBool() && !(bool)result, "a live OS script receiver can query a process");
    }

    for (auto callback : callbacks)
    {
        check(callback(var::NativeFunctionArgs(var(), &argument, 1)).isVoid(),
            "OS callbacks reject a missing receiver");
        check(callback(var::NativeFunctionArgs(retained, &argument, 1)).isVoid(),
            "OS callbacks reject a deleted receiver");
    }
}

static void testSequenceDuringProjectClear()
{
    struct Listener : Sequence::AsyncListener
    {
        void newMessage(const Sequence::SequenceEvent& event) override
        {
            if (event.type == Sequence::SequenceEvent::PLAY_STATE_CHANGED) ++playStateEvents;
        }
        int playStateEvents = 0;
    } listener;

    ChataigneSequence sequence;
    sequence.addAsyncSequenceListener(&listener);
    auto row = std::make_unique<SequenceUI>(&sequence);
    sequence.playTrigger->trigger();
    check(sequence.isPlaying->boolValue() && listener.playStateEvents == 1, "the sequence row receives normal play events");
    {
        const ScopedValueSetter<bool> clearing(Engine::mainEngine->isClearing, true);
        row.reset();
        sequence.setBeingEdited(true);
        sequence.clearItem();
    }
    pumpMessages(30);
    check(!sequence.isPlaying->boolValue() && listener.playStateEvents == 1,
        "clearing a playing sequence suppresses its transport UI event");
    sequence.removeAsyncSequenceListener(&listener);
}

static void testLinkedCustomVariableRemoval()
{
    GenericControllableManager manager("Source variables");
    GenericControllableManagerLinkedContainer mirrors("Exposed variables", &manager, true);
    auto* first = new GenericControllableItem(new BoolParameter("First", "", false));
    auto* second = new GenericControllableItem(new BoolParameter("Second", "", false));
    manager.addItems({ first, second }, var(), false);
    auto* firstSource = static_cast<Parameter*>(first->controllable);
    auto* secondSource = static_cast<Parameter*>(second->controllable);
    auto* firstMirror = mirrors.getParameterForSource(firstSource);
    auto* secondMirror = mirrors.getParameterForSource(secondSource);
    check(firstMirror != nullptr && secondMirror != nullptr, "bulk-added variables are exposed");
    firstMirror->setNiceName("Renamed mirror");
    firstMirror->setValue(true);
    check(firstSource->boolValue(), "editing the exposed variable updates its source");

    WeakReference<Parameter> firstRef(firstMirror), secondRef(secondMirror);
    manager.removeItems({ first, second }, false);
    check(firstRef.wasObjectDeleted() && secondRef.wasObjectDeleted(),
        "bulk deletion removes all mirrors by source identity");
}

static void testTargetSelectionWithoutRoot()
{
    ControllableContainer root("Target root");
    ControllableContainer destination("Destination");
    root.addChildControllableContainer(&destination);
    TargetParameter target("Container target", "", "", &root);
    target.targetType = TargetParameter::CONTAINER;
    const auto address = destination.getControlAddress(&root);

    target.setRootContainer(nullptr, false, false);
    target.setValue(address);
    check(target.getTargetContainer() == nullptr && target.stringValue() == address,
        "a rootless target keeps the saved address");
    target.setRootContainer(&root, false, false);
    target.setValueFromTarget(&destination, false, false);
    check(target.getTargetContainer() == &destination, "choosing the saved address restores the target");
}

static void testOSCQueryStructureDelivery()
{
    struct TestModule : GenericOSCQueryModule
    {
        TestModule(int port, int& updates) : GenericOSCQueryModule("OSCQuery test", port), updates(updates) {}

        void updateTreeFromData(var data) override
        {
            if (data.getProperty("FULL_PATH", var()).toString() == "/") ++updates;
        }

        int& updates;
    };

    for (bool removeBeforeDelivery : { false, true })
    {
        StreamingSocket listener;
        check(listener.createListener(0, "127.0.0.1"), "bind a loopback OSCQuery server");
        const auto port = listener.getBoundPort();
        int updates = 0;
        bool responseSent = false;
        auto module = std::make_unique<TestModule>(port, updates);
        std::thread server([&]
        {
            if (listener.waitUntilReady(true, 3000) != 1) return;
            std::unique_ptr<StreamingSocket> client(listener.waitForNextConnection());
            if (client == nullptr || client->waitUntilReady(true, 3000) != 1) return;
            char request[4096];
            if (client->read(request, sizeof(request), false) <= 0) return;
            const String body = R"({"FULL_PATH":"/"})";
            const auto response = "HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: application/json\r\nContent-Length: "
                + String(body.getNumBytesAsUTF8()) + "\r\n\r\n" + body;
            const auto responseSize = static_cast<int>(response.getNumBytesAsUTF8());
            responseSent = client->write(response.toRawUTF8(), responseSize) == responseSize;
        });
        module->requestStructure();
        server.join();
        check(responseSent, "the loopback server sends the OSCQuery structure");
        check(updates == 0, "OSCQuery queues structure updates for message dispatch");
        if (removeBeforeDelivery) module.reset();
        pumpMessages(30);
        check(updates == (removeBeforeDelivery ? 0 : 1), "only a live OSCQuery module receives the queued structure");
    }
}

static void testRemoteOSCTriggerDelivery()
{
    struct Listener : Trigger::TriggerListener
    {
        void triggerTriggered(Trigger*) override
        {
            if (MessageManager::getInstance()->isThisTheMessageThread()) ++callsOnMessageThread;
        }
        int callsOnMessageThread = 0;
    } listener;

    DatagramSocket socket;
    check(socket.bindToPort(0, "127.0.0.1"), "bind a loopback OSC socket");
    OSCRemoteControl remote;
    remote.enabled->setValue(true, true);
    check(remote.receiver.connectToSocket(socket), "attach the remote control receiver");
    OSCSender sender;
    check(sender.connect("127.0.0.1", socket.getBoundPort()), "connect the OSC sender");
    auto* trigger = Engine::mainEngine->addTrigger("OSC test trigger", "");
    trigger->addTriggerListener(&listener);
    const auto address = trigger->getControlAddress();
    OSCBundle inner, outer;
    inner.addElement(OSCMessage(address));
    outer.addElement(inner);
    check(sender.send(OSCMessage(address)) && sender.send(outer), "send a trigger and a nested OSC bundle");
    for (int attempt = 0; attempt < 100 && listener.callsOnMessageThread < 2; ++attempt) pumpMessages(10);
    trigger->removeTriggerListener(&listener);
    Engine::mainEngine->removeControllable(trigger);
    check(listener.callsOnMessageThread == 2, "OSC trigger feedback runs on the message thread");
}

static void testVideoSurfaceRetirement()
{
    auto surface = CompositionRenderer::CompositionSurface::create(nullptr);
    juce::Component::SafePointer<CompositionRenderer::CompositionSurface> component(surface.get());
    surface->showGL();
    auto renderSnapshot = surface;

    surface->hideGL();
    surface.reset();
    check(component != nullptr, "closing a video surface keeps a pending render snapshot alive");

    std::thread render([snapshot = std::move(renderSnapshot)]() mutable { snapshot.reset(); });
    render.join();
    check(component != nullptr, "the render thread does not destroy the JUCE component");

    pumpMessages(30);
    check(component == nullptr, "the message thread retires the closed video surface");
}

static void testVideoIdleLifecycle()
{
    Component host;
    host.setSize(64, 64);
    host.addToDesktop(0);
    host.setVisible(true);
    auto* holder = VideoGLContext::getInstance();
    holder->setup(&host);

    auto* manager = ChataigneSequenceManager::getInstance();
    auto* sequence = static_cast<ChataigneSequence*>(manager->addItem());
    auto* layer = new ChataigneVideoLayer(sequence, var());
    sequence->layerManager->addItem(layer);
    pumpMessages(50);
    auto* player = static_cast<MPVPlayer*>(layer->moviePlayer.get());
    check(!holder->context.isAttached() && player->mpv == nullptr && player->pipeThread == nullptr,
        "an empty video layer leaves OpenGL, mpv and its audio pipe idle");

    const TemporaryFile still(".png");
    {
        Image image(Image::RGB, 64, 32, true);
        Graphics g(image);
        g.fillAll(Colours::red);
        FileOutputStream stream(still.getFile());
        check(stream.openedOk() && PNGImageFormat().writeImageToStream(image, stream),
            "write a still image for the video idle test");
    }

    auto surface = CompositionRenderer::CompositionSurface::create(holder);
    surface->setSize(64, 32);
    auto* clip = layer->createVideoClip();
    layer->clipManager.addItem(clip);
    clip->filePath->setValue(still.getFile().getFullPathName());
    surface->showGL();
    for (int i = 0; i < 250; ++i)
    {
        const auto image = surface->getLatestImage();
        if (image.isValid() && image.getPixelAt(32, 16).getRed() > 200) break;
        pumpMessages(20);
    }
    const auto frame = surface->getLatestImage();
    check(holder->context.isAttached() && player->isGLInit()
        && frame.isValid() && frame.getPixelAt(32, 16).getRed() > 200,
        "the first clip initializes playback and reaches the compositor");

    surface->hideGL();
    pumpMessages(50);
    check(holder->context.isAttached(), "hiding the preview keeps an active player alive");
    layer->clipManager.removeItem(clip, false);
    for (int i = 0; i < 250 && holder->context.isAttached(); ++i) pumpMessages(20);
    check(!holder->context.isAttached() && !MPVPlayer::hasDeferredPlayers()
        && !MPVTimers::getInstance()->isTimerRunning() && !surface->getLatestImage().isValid(),
        "removing the last clip releases the context, timers and retained preview frame");

    surface->showGL();
    for (int i = 0; i < 250 && !surface->getLatestImage().isValid(); ++i) pumpMessages(20);
    check(holder->context.isAttached() && surface->getLatestImage().isValid(),
        "an output can render after the context was released");
    surface->hideGL();
    pumpMessages(50);
    check(!holder->context.isAttached(), "closing the last output returns the holder to idle");
    manager->removeItem(sequence, false);
    holder->detach();
}

struct CallbackListener : ParameterListener
{
    std::function<void()> callback;
    void parameterValueChanged(Parameter*) override { callback(); }
};

struct AsyncParameterCallback : Parameter::AsyncListener
{
    std::function<void()> callback;
    void newMessage(const Parameter::ParameterEvent&) override { callback(); }
};

struct FeedbackCallback : ControllableContainerListener
{
    std::function<void()> callback;
    void controllableFeedbackUpdate(ControllableContainer*, Controllable*) override { callback(); }
};

static void testParameterDeletion()
{
    for (int mode = 0; mode < 4; ++mode)
    {
        std::unique_ptr<Parameter> parameter;
        if (mode == 0) parameter = std::make_unique<FloatParameter>("Temporary", "", 0);
        else
        {
            auto enumeration = std::make_unique<EnumParameter>("Temporary", "");
            enumeration->addOption("First", 10)->addOption("Second", 20);
            parameter = std::move(enumeration);
        }
        WeakReference<Parameter> reference(parameter.get());
        CallbackListener deletingListener, followingListener;
        int followingCalls = 0;
        deletingListener.callback = [&] { parameter.reset(); };
        followingListener.callback = [&] { ++followingCalls; };
        parameter->addParameterListener(&deletingListener);
        parameter->addParameterListener(&followingListener);
        if (mode == 0) parameter->setValue(1);
        if (mode == 1) static_cast<EnumParameter*>(parameter.get())->setNext(true, false);
        if (mode == 2) static_cast<EnumParameter*>(parameter.get())->setPrev(true, false);
        if (mode == 3) static_cast<EnumParameter*>(parameter.get())->setValueWithData(20);
        check(reference == nullptr, "listener can delete the source parameter");
        check(followingCalls == 0, "notification stops after its source is deleted");
    }

    EnumParameter empty("Empty", "");
    empty.setNext(true, false);
    empty.setPrev(true, false);
    check(!empty.setValueAtIndex(-1) && !empty.setValueAtIndex(0), "invalid enum indices are rejected");
    empty.addOption("Only", 1);
    check(!empty.setValueAtIndex(-1), "negative index is rejected for populated enums");

    AutomationKey key;
    key.value->setValue(0.75);
    key.easing.reset();
    check(key.getValueAt(0) == 0.75f, "key with no easing returns its value");
    key.setEasing(Easing::BEZIER);
    check(key.getValueAt(0) == 0.75f, "zero-length key returns its value");
}

static void testAudioModuleDestruction()
{
    ChataigneSequence sequence;
    sequence.ltcMode->setValueWithData(ChataigneSequence::SEND);
    sequence.ltcModuleTarget->enabled = true;
    for (int i = 0; i < 3; ++i)
    {
        auto module = std::make_unique<AudioModule>();
        module->commandTester->setCommand(module->getCommandDefinitionFor("", "Play audio file"));
        check(module->commandTester->command != nullptr, "standalone sound card has a live command tester");
        auto* first = static_cast<ChataigneAudioLayer*>(sequence.layerManager->addItem(
            new ChataigneAudioLayer(&sequence, var()), var(), false));
        auto* second = static_cast<ChataigneAudioLayer*>(sequence.layerManager->addItem(
            new ChataigneAudioLayer(&sequence, var()), var(), false));
        first->setAudioModule(module.get());
        second->setAudioModule(module.get());
        sequence.setLTCAudioModule(module.get());
        sequence.setMasterAudioLayer(first);
        check(sequence.ltcAudioModule == module.get() && sequence.masterAudioModule == module.get(),
            "LTC sender and audio clock share the sound card");
        module.reset();
        check(sequence.ltcAudioModule == nullptr && sequence.masterAudioModule == nullptr,
            "sound card destruction detaches LTC and sequence clock before device manager teardown");
        check(first->audioModule == nullptr && second->audioModule == nullptr,
            "all audio layers detach during sound card destruction");
        sequence.updateLTCSender();
        sequence.layerManager->clear();
    }
}

static void testQueuedParameterDestruction()
{
    auto parameter = std::make_unique<FloatParameter>("Queued value", "", 0);
    auto* raw = parameter.get();
    int calls = 0;
    CallbackListener listener;
    listener.callback = [&] { ++calls; };
    raw->addParameterListener(&listener);
    std::thread producer([raw] { raw->setValue(1); });
    producer.join();
    std::thread destroyBeforeDelivery([&] { parameter.reset(); });
    destroyBeforeDelivery.join();
    pumpMessages(30);
    check(calls == 0, "queued update is cancelled before delivery after worker destruction");

    parameter = std::make_unique<FloatParameter>("Reentrant value", "", 0);
    AsyncParameterCallback deletingListener, followingListener, coalescedListener;
    deletingListener.callback = [&] { parameter.reset(); };
    followingListener.callback = [&] { ++calls; };
    coalescedListener.callback = followingListener.callback;
    parameter->addAsyncParameterListener(&deletingListener);
    parameter->addAsyncParameterListener(&followingListener);
    parameter->addAsyncCoalescedParameterListener(&coalescedListener);
    parameter->setValue(1);
    pumpMessages(30);
    check(parameter == nullptr && calls == 0, "notifier stops if a synchronous listener deletes its owner");

    parameter = std::make_unique<FloatParameter>("In-flight value", "", 0);
    raw = parameter.get();
    WaitableEvent deliveryStarted, destroyStarted;
    std::atomic<bool> destroyed{false};
    bool waitedForDelivery = false;
    listener.callback = [&]
    {
        deliveryStarted.signal();
        if (destroyStarted.wait(1000))
        {
            Thread::sleep(30);
            waitedForDelivery = !destroyed.load();
        }
    };
    parameter->addParameterListener(&listener);
    std::thread post([raw] { raw->setValue(1); });
    post.join();
    std::thread destroyDuringDelivery([&]
    {
        if (deliveryStarted.wait(2000))
        {
            destroyStarted.signal();
            parameter.reset();
            destroyed.store(true);
        }
    });
    pumpMessages(60);
    destroyDuringDelivery.join();
    check(waitedForDelivery && destroyed.load(), "worker destruction waits for message-thread notification to finish");
}

static void testReentrantContainerFeedback()
{
    auto container = std::make_unique<ControllableContainer>("Values");
    auto* value = container->addFloatParameter("Axis", "", 0);
    FeedbackCallback deletingListener, followingListener;
    int followingCalls = 0;
    deletingListener.callback = [&] { container.reset(); };
    followingListener.callback = [&] { ++followingCalls; };
    container->addControllableContainerListener(&deletingListener);
    container->addControllableContainerListener(&followingListener);
    value->setValue(1);
    check(container == nullptr && followingCalls == 0, "feedback stops when the value and its container are deleted");
}

static void testRouterValuesCannotBeAddedManually()
{
    ModuleRouter router;
    GenericManagerEditor<ModuleRouterValue> editor(&router.sourceValues, true);
    PopupMenu menu;
    editor.addPopupMenuItems(&menu);
    check(menu.getNumItems() == 0, "router source values do not expose Add or Paste");
    editor.handleMenuSelectedID(1101);
    check(editor.addItemFromMenu(true) == nullptr && router.sourceValues.createItem() == nullptr,
        "router rejects an add action without a source");

    Module source("Source");
    auto* value = source.valuesCC.addFloatParameter("Source value", "", 0);
    router.setSourceModule(&source);
    check(router.getRouterValueForControllable(value) != nullptr, "a real source still creates its router values");
    router.setSourceModule(nullptr);
}

static void testDashboardMenuLifetime()
{
    auto* dashboards = DashboardManager::getInstance();
    dashboards->editMode->setValue(true);
    auto* dashboard = dashboards->addItem(new Dashboard(), var(), false);
    DashboardManagerView view("Dashboards", dashboards);
    view.setCurrentDashboard(dashboard);
    auto* canvas = view.currentItemManagerUI.get();
    check(canvas != nullptr, "dashboard canvas is available");

    auto finishMenu = [](int result)
    {
        auto* modal = ModalComponentManager::getInstance()->getModalComponent(0);
        check(modal != nullptr, "dashboard menu is open");
        modal->exitModalState(result);
    };

    canvas->showMenuAndAddItem(false, { 10, 10 });
    finishMenu(-2);
    pumpMessages(30);
    check(dashboard->itemManager.items.size() == 1
        && dynamic_cast<DashboardCommentItem*>(dashboard->itemManager.items[0]) != nullptr, "dashboard can still add a comment");

    canvas->showMenuAndAddItem(false, { 10, 10 });
    finishMenu(-2);
    dashboards->removeItems({ dashboard }, false);
    check(view.currentItemManagerUI == nullptr && view.currentDashboard == nullptr, "bulk removal drops the old canvas");
    pumpMessages(30);

    auto manager = std::make_unique<DashboardItemManager>();
    auto orphanedCanvas = std::make_unique<DashboardItemManagerUI>(manager.get());
    manager.reset();
    orphanedCanvas->showMenuAndAddItem(false, { 10, 10 });
    check(ModalComponentManager::getInstance()->getModalComponent(0) == nullptr, "a removed manager cannot open a dashboard menu");
}

static void testAudioCommandTeardown()
{
    auto* modules = ModuleManager::getInstance();
    auto* audio = static_cast<AudioModule*>(modules->addItem(new AudioModule(), var(), false));
    auto survivingCommand = std::make_unique<PlayAudioFileCommand>(audio, ACTION, var(), nullptr);
    auto commandRemovedDuringClear = std::make_unique<PlayAudioFileCommand>(audio, ACTION, var(), nullptr);
    auto removedNodeID = commandRemovedDuringClear->graphID;
    audio->isClearing = true;
    commandRemovedDuringClear.reset();
    check(audio->graph.getNodeForId(removedNodeID) == nullptr, "a clearing module releases a deleted command's processor");
    audio->isClearing = false;

    audio->commandTester->setCommand(audio->getCommandDefinitionFor("", "Play audio file"));
    check(dynamic_cast<PlayAudioFileCommand*>(audio->commandTester->command.get()) != nullptr,
        "sound card command tester has a live command before File New");

    MPVPlayer player;
    audio->currentSampleRate = 48000;
    player.setTargetAudioModule(audio);
    player.setupAudio();
    check(player.getAudioProcessor() != nullptr, "video player has an audio graph node before File New");
    Engine::mainEngine->createNewGraph();
    check(survivingCommand->audioModule == nullptr && survivingCommand->currentProcessor == nullptr,
        "File New detaches surviving commands before destroying the audio graph");
    check(player.targetAudioModule == nullptr && player.getAudioProcessor() == nullptr,
        "File New detaches an MPV player that outlives its audio graph");
    survivingCommand.reset();
    pumpMessages(30);
}

static void testPresetInterpolation()
{
    CVGroup group;
    FloatParameter source("Value", "", 0);
    group.addItemFromParameter(&source, false);
    auto* parameter = static_cast<Parameter*>(group.values.items[0]->controllable);
    parameter->setValue(10);
    auto* first = group.pm->addItem(nullptr, var(), false);
    first->values.syncValues();
    parameter->setValue(20);
    auto* second = group.pm->addItem(nullptr, var(), false);
    second->values.syncValues();
    parameter->setValue(0);

    for (int i = 0; i < 12; ++i)
        group.goToPreset(i % 2 == 0 ? first : second, 0.04f, &group.defaultInterpolation);
    check(group.waitForThreadToExit(2000), "rapidly replacing preset interpolation stops the previous worker cleanly");
    check(std::abs(parameter->doubleValue() - 20) < 0.001, "replacement reaches the final preset");
    auto* cubic = dynamic_cast<CubicEasing*>(group.interpolationCurveSnapshot->items[0]->easing.get());
    check(cubic != nullptr && cubic->uniformLUT.isEmpty(), "realtime Bezier does not build an unused lookup table");
    pumpMessages(20);

    std::thread request([&] { group.goToPreset(first, 0.04f, &group.defaultInterpolation); });
    request.join();
    pumpMessages(150);
    check(group.waitForThreadToExit(2000), "worker-originated preset request completes");
    check(std::abs(parameter->doubleValue() - 10) < 0.001, "worker-originated request reaches its target");
    group.goToPreset(second, 0, &group.defaultInterpolation);
    check(parameter->doubleValue() == 20 && !group.isThreadRunning(), "immediate preset cancels interpolation");
    group.goToPreset(first, 10, &group.defaultInterpolation);
    group.stopInterpolation();
    check(!group.isThreadRunning(), "long interpolation stops cooperatively");
}

static void testMQTTPublishing(int port)
{
    auto module = std::make_unique<MQTTClientModule>();
    module->port->setValue(port);
    module->clientId->setValue("chataigne-crash-regression");
    module->protocol->setValueWithData(MQTTTopic::RAW);
    auto* subscription = new MQTTTopic();
    subscription->topic->setValue("codex/crash-regression");
    module->topicsManager.addItem(subscription, var(), false);
    const double deadline = Time::getMillisecondCounterHiRes() + 5000;
    while (!module->isConnected->boolValue() && Time::getMillisecondCounterHiRes() < deadline) pumpMessages(10);
    check(module->isConnected->boolValue(), "MQTT connects to isolated local broker");
    pumpMessages(100);
    auto* received = module->valuesCC.getParameterByName("codex/crash-regression", true);
    check(received != nullptr, "raw MQTT subscription has a value");
    CallbackListener listener;
    int receivedCount = 0;
    bool callbacksOnMessageThread = true;
    listener.callback = [&]
    {
        ++receivedCount;
        callbacksOnMessageThread &= MessageManager::getInstance()->isThisTheMessageThread();
    };
    received->addParameterListener(&listener);

    std::atomic<int> finished{ 0 };
    std::vector<std::thread> publishers;
    for (int thread = 0; thread < 4; ++thread)
        publishers.emplace_back([&, thread]
        {
            for (int i = 0; i < 300; ++i)
            {
                module->publishMessage("codex/crash-regression", String(thread) + ":" + String(i));
                Thread::sleep(1);
            }
            ++finished;
        });
    pumpMessages(150);
    module->clientId->setValue("chataigne-crash-regression-reconnected");
    while (finished.load() < 4) pumpMessages(10);
    for (auto& publisher : publishers) publisher.join();
    const double reconnectDeadline = Time::getMillisecondCounterHiRes() + 5000;
    while (!module->isConnected->boolValue() && Time::getMillisecondCounterHiRes() < reconnectDeadline) pumpMessages(10);
    const bool reconnected = module->isConnected->boolValue();
    pumpMessages(100);
    module->publishMessage("codex/crash-regression", "finished");
    const double receiveDeadline = Time::getMillisecondCounterHiRes() + 5000;
    while (received->stringValue() != "finished" && Time::getMillisecondCounterHiRes() < receiveDeadline) pumpMessages(10);
    received->removeParameterListener(&listener);
    check(reconnected && received->stringValue() == "finished", "MQTT reconnects and delivers after concurrent publishing");
    check(receivedCount > 1 && callbacksOnMessageThread, "MQTT payload callbacks reach the model on the message thread");
    module.reset();
    pumpMessages(20);
    std::cout << "MQTT stress passed (4 publishers, 1200 messages, reconnect, UI delivery, teardown)\n";
}

int main(int argc, char** argv)
{
    ScopedJuceInitialiser_GUI gui;
    CrashTestApplication app;
    app.engine.reset(new ChataigneEngine());
    try
    {
        if (argc > 1) testMQTTPublishing(std::atoi(argv[1]));
        else
        {
            testParameterDeletion();
            testQueuedParameterDestruction();
            testReentrantContainerFeedback();
            testOSScriptReceivers();
            testSequenceDuringProjectClear();
            testLinkedCustomVariableRemoval();
            testTargetSelectionWithoutRoot();
            testRemoteOSCTriggerDelivery();
            testOSCQueryStructureDelivery();
            testRouterValuesCannotBeAddedManually();
            testDashboardMenuLifetime();
            testAudioModuleDestruction();
            testAudioCommandTeardown();
            testVideoSurfaceRetirement();
            testVideoIdleLifecycle();
            testPresetInterpolation();
            std::cout << "Crash lifetime regression tests passed\n";
        }
    }
    catch (const std::exception& error)
    {
        std::cerr << "Crash lifetime regression failed: " << error.what() << '\n';
        app.engine.reset();
        return 1;
    }
    app.engine.reset();
    return 0;
}
