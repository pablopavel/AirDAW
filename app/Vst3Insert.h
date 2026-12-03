// Hosts a VST3 plugin as an AirDAW insert (effects in insert slots, the Hit Record Meter) or as a MIDI track's
// instrument (isInstrument(): note events are queued on the audio thread and passed with the next block).
#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <memory>
#include "airdaw/engine.h"
#include "airdaw/insert.h"

class Vst3Insert : public airdaw::InsertProcessor {
 public:
  // Message thread only. Returns nullptr and fills `error` on failure. `maxBlock`: the engine's largest block
  // (Engine::maxBlock(), the audio device's buffer size), told to the plugin. `which`: the plugin's name for a .vst3
  // that holds several (empty: the first).
  static std::unique_ptr<Vst3Insert> load(const juce::File& vst3, double sampleRate, int maxBlock, juce::String& error, const juce::String& which = {}) {
    maxBlock = juce::jlimit(16, airdaw::kMaxBlock, maxBlock);
    static juce::AudioPluginFormatManager manager;
    static bool init = false;
    if (!init) { manager.addFormat(new juce::VST3PluginFormat()); init = true; }

    juce::OwnedArray<juce::PluginDescription> found;
    for (auto* fmt : manager.getFormats()) fmt->findAllTypesForFile(found, vst3.getFullPathName());
    if (found.isEmpty()) { error = "No VST3 plugin found in " + vst3.getFileName(); return nullptr; }
    int pick = 0;
    if (which.isNotEmpty()) for (int i = 0; i < found.size(); ++i) if (found[i]->name == which) { pick = i; break; }
    const auto& desc = *found[pick];

    auto instance = manager.createPluginInstance(desc, sampleRate, maxBlock, error);
    if (!instance) return nullptr;

    // Ask for stereo in/out (an instrument: stereo out); plugins that cannot do it keep their own layout.
    juce::AudioProcessor::BusesLayout want = instance->getBusesLayout();
    if (instance->getBusCount(true) > 0 && !desc.isInstrument) want.inputBuses.set(0, juce::AudioChannelSet::stereo());
    if (instance->getBusCount(false) > 0) want.outputBuses.set(0, juce::AudioChannelSet::stereo());
    if (instance->checkBusesLayoutSupported(want)) instance->setBusesLayout(want);
    instance->prepareToPlay(sampleRate, maxBlock);

    std::unique_ptr<Vst3Insert> r(new Vst3Insert());
    r->plugin_ = std::shared_ptr<juce::AudioPluginInstance>(std::move(instance));
    r->path_ = vst3.getFullPathName().toStdString();
    r->name_ = desc.name.toStdString();
    r->which_ = found.size() > 1 ? desc.name.toStdString() : std::string();
    r->instrument_ = desc.isInstrument;
    r->channels_ = juce::jmax(2, r->plugin_->getTotalNumInputChannels(), r->plugin_->getTotalNumOutputChannels());
    r->scratch_.setSize(r->channels_, maxBlock);
    r->scratch_.clear();
    r->inCh_ = r->plugin_->getTotalNumInputChannels(); r->outCh_ = r->plugin_->getTotalNumOutputChannels();
    r->midi_.ensureSize(16384);  // note events are added on the audio thread: no allocation there
    int n = 0;
    for (auto* p : r->plugin_->getParameters()) {
      if (n++ >= 256) break;
      r->params_.push_back({p->getName(64).toStdString(), p->getLabel().toStdString(), p->getDefaultValue()});
    }
    return r;
  }
  // A session id ("vst3:<path>" or "vst3:<path>#<name>") back into a plugin.
  static std::unique_ptr<Vst3Insert> fromSessionId(const std::string& id, double sampleRate, int maxBlock, juce::String& error) {
    if (id.rfind("vst3:", 0) != 0) return nullptr;
    const juce::String rest(id.substr(5));
    const auto hash = rest.lastIndexOfChar('#');
    const bool named = hash > 0 && !juce::File(rest).exists();
    return load(juce::File(named ? rest.substring(0, hash) : rest), sampleRate, maxBlock, error, named ? rest.substring(hash + 1) : juce::String());
  }

  // The editor window keeps its own reference, so it stays valid while the engine is being rebuilt.
  std::shared_ptr<juce::AudioPluginInstance> plugin() const { return plugin_; }

  const std::string& name() const override { return name_; }
  std::string sessionId() const override { return "vst3:" + path_ + (which_.empty() ? std::string() : "#" + which_); }
  const std::string& path() const { return path_; }
  int numParams() const override { return (int)params_.size(); }
  const std::vector<airdaw::FxParamInfo>& params() const override { return params_; }
  void setParam(int i, float v) override { if (auto* p = param(i)) p->setValueNotifyingHost(v); }
  float getParam(int i) const override { auto* p = param(i); return p ? p->getValue() : 0.f; }
  std::string paramDisplay(int i) override { auto* p = param(i); return p ? p->getCurrentValueAsText().toStdString() : std::string(); }
  void setBypass(bool b) override { bypass_.store(b); }
  bool bypassed() const override { return bypass_.load(); }
  int latencySamples() const override { return plugin_->getLatencySamples(); }

  // Instruments: events for the next process() call (audio thread).
  bool isInstrument() const override { return instrument_; }
  void noteOn(int note, float vel, int off) override {
    midi_.addEvent(juce::MidiMessage::noteOn(1, juce::jlimit(0, 127, note), (juce::uint8)juce::jlimit(1, 127, juce::roundToInt(vel * 127.f))), off);
  }
  void noteOff(int note, int off) override { midi_.addEvent(juce::MidiMessage::noteOff(1, juce::jlimit(0, 127, note)), off); }
  void allNotesOff() override { midi_.addEvent(juce::MidiMessage::allNotesOff(1), 0); }

  std::string saveState() override {
    juce::MemoryBlock mb; plugin_->getStateInformation(mb); return mb.toBase64Encoding().toStdString();
  }
  void loadState(const std::string& s) override {
    juce::MemoryBlock mb;
    if (mb.fromBase64Encoding(juce::String(s))) plugin_->setStateInformation(mb.getData(), (int)mb.getSize());
  }

  void process(float* l, float* r, int n) override {
    if (bypass_.load(std::memory_order_relaxed)) { midi_.clear(); return; }
    juce::ScopedNoDenormals noDenormals;
    float* ch0 = scratch_.getWritePointer(0);
    if (instrument_) for (int c = 0; c < channels_; ++c) juce::FloatVectorOperations::clear(scratch_.getWritePointer(c), n);
    else {
      std::copy(l, l + n, ch0);
      if (channels_ > 1) std::copy(r, r + n, scratch_.getWritePointer(1));
      for (int c = 2; c < channels_; ++c) juce::FloatVectorOperations::clear(scratch_.getWritePointer(c), n);
    }
    juce::AudioBuffer<float> view(scratch_.getArrayOfWritePointers(), channels_, n);  // no allocation
    if (!instrument_) midi_.clear();
    plugin_->processBlock(view, midi_);
    midi_.clear();
    std::copy(scratch_.getReadPointer(0), scratch_.getReadPointer(0) + n, l);
    const float* src = scratch_.getReadPointer(outCh_ >= 2 ? 1 : 0);
    std::copy(src, src + n, r);
  }

 private:
  Vst3Insert() = default;
  juce::AudioProcessorParameter* param(int i) const {
    auto& ps = plugin_->getParameters(); return i >= 0 && i < ps.size() ? ps[i] : nullptr;
  }
  std::shared_ptr<juce::AudioPluginInstance> plugin_;
  std::string name_, path_, which_;
  bool instrument_ = false;
  std::vector<airdaw::FxParamInfo> params_;
  juce::AudioBuffer<float> scratch_;
  juce::MidiBuffer midi_;
  int channels_ = 2, inCh_ = 2, outCh_ = 2;
  std::atomic<bool> bypass_{false};
};
