#ifdef _WIN32
#include <windows.h> // without NOMINMAX on purpose: its min/max macros must not break openal.hpp
#endif
#include <openal.hpp>

#include <vector>

// Renders into memory: never touches a sound card.
int main()
{
    auto device = openal::LoopbackDevice<float>::open(48000, openal::Channels::Mono);
    if (!device)
        return 1;
    const auto context = openal::Context::create(*device);
    if (!context)
        return 2;
    const auto sound = openal::Buffer::create(*context, std::vector<float>(4800, 0.5f), openal::Channels::Mono, 48000);
    auto source = openal::Source::create(*context);
    if (!sound || !source || !source->setBuffer(*sound) || !source->play())
        return 3;
    std::vector<float> out(480);
    return device->render(out) && out.back() > 0.1f ? 0 : 4;
}
