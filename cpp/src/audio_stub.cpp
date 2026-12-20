#include "audio.h"

namespace ecwcli {

std::vector<AudioDevice> listAudioDevices()
{
    return {};
}

bool selectAudioDevice(const std::string&, AudioDevice&, std::string& error)
{
    error = "Live audio output is not available in this build";
    return false;
}

std::unique_ptr<AudioStream> openAudioStream(
    const AudioDevice&, std::optional<int>, int&, std::string& error,
    int prebufferMs)
{
    (void)prebufferMs;
    error = "Live audio output is not available in this build";
    return nullptr;
}

} // namespace ecwcli
