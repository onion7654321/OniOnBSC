#include "DistrhoPlugin.hpp"
#include "Inspector.hpp"
#include <cstring>

START_NAMESPACE_DISTRHO
class OniOnBSC final : public Plugin, public onion::Inspector {
    std::string defaults;
  public:
    OniOnBSC() : Plugin(0, 0, 1), defaults(onion::loadDefaults().encode()) {
        setOptions(onion::Options::decode(defaults.c_str()));
    }
    const char* getLabel() const override { return "OniOnBSC"; }
    const char* getDescription() const override { return "Local tempo and key analyzer"; }
    const char* getMaker() const override { return "Mi Audio"; }
    const char* getLicense() const override { return "MIT"; }
    uint32_t getVersion() const override { return d_version(2, 4, 1); }
    void initParameter(uint32_t, Parameter&) override {}
    void initAudioPort(bool input, uint32_t index, AudioPort& port) override {
        Plugin::initAudioPort(input, index, port);
        port.groupId = kPortGroupStereo;
    }
    void initState(uint32_t, State& state) override {
        state.key = onion::settingsKey;
        state.label = "Analysis settings";
        state.defaultValue = defaults.c_str();
    }
    void setState(const char* key, const char* value) override {
        if (key && std::strcmp(key, onion::settingsKey) == 0)
            setOptions(onion::Options::decode(value));
    }
    void run(const float** inputs, float** outputs, uint32_t frames) override {
        const auto& transport = getTimePosition();
        const double rate = std::max(8000., getSampleRate());
        const double project = transport.playing && transport.projectFrame >= 0 ? transport.projectFrame / rate : -1.;
        const double tempo = transport.hostTempoValid ? transport.bbt.beatsPerMinute : 0.;
        process(inputs, outputs, frames, rate, transport.playing, tempo, project);
    }
};
Plugin* createPlugin() { return new OniOnBSC; }
onion::Inspector* onionInspector(Plugin* plugin) { return static_cast<OniOnBSC*>(plugin); }
END_NAMESPACE_DISTRHO
