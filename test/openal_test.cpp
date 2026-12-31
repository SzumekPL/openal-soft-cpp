#undef NDEBUG // keep asserts in Release builds
#define None 0L // as <X11/X.h> does: the header must compile after it
#include <openal.hpp>
#undef None

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>
#ifdef _MSC_VER
#include <crtdbg.h>
#endif

// The wrapper must behave exactly like the C API, above all on bad input and on calls in the wrong order: the
// same error code after every call and the same rendered bytes. The raw side is written the usual C way, with
// a current context and alGetError; the wrapper never touches that current context.
// No sound card and no sound: everything renders into memory (ALC_SOFT_loopback), and main() allows OpenAL
// Soft only its silent "null" driver before the first call, for the few tests of Device::open.
// Deliberate differences (fixes):
//  1. An old error is never reported for a new call. alGetError and alcGetError keep it until somebody reads it.
//  2. Out of memory in alBufferData, alSourceQueueBuffers and alSourcei(AL_BUFFER), also with buffer 0: C only
//     logs it, alGetError says AL_NO_ERROR. The wrapper gives out_of_memory.
//  3. A buffer of another device: ids are per device, so C takes whatever buffer has that number there.
//     The wrapper gives invalid_name.
//  4. A buffer that a source uses cannot be deleted: the wrapper keeps it until the source lets go of it.
//     C gives AL_INVALID_OPERATION and leaves the buffer to the caller.
//  5. Over INT_MAX bytes in a buffer, or frames in render(): invalid_value. In C the length wraps.
//  6. A LoopbackDevice has its format from the start. In C it is stereo float until the first context exists,
//     so alcRenderSamplesSOFT writes past the end of a buffer meant for a smaller format.
//  7. Device::open() without a name never opens the silent "No Output" device.
//  8. A number over 1e18 in a position, velocity or orientation is invalid_value. C takes it, but its square is
//     infinity from about 1.8e19 on: the sound gets too loud and has no direction. Near the largest float C hangs, or
//     reads out of bounds with HRTF.
//  9. A moved-from object gives invalid_name, invalid_device or invalid_context. C would crash on NULL.

// ---- Fails one chosen allocation, also inside OpenAL Soft (it is linked statically) --------------
namespace {
std::atomic<int> failCountdown{0}; // 1: the next allocation throws, 0: none does
void maybeFail()
{
    if (failCountdown.load() > 0 && failCountdown.fetch_sub(1) == 1)
        throw std::bad_alloc();
}
void* alignedAlloc(std::size_t size, std::size_t align)
{
#ifdef _WIN32
    void* p = _aligned_malloc(size ? size : 1, align);
#else
    void* p = std::aligned_alloc(align, (std::max<std::size_t>(size, 1) + align - 1) / align * align);
#endif
    return p ? p : throw std::bad_alloc();
}
void alignedFree(void* p) noexcept
{
#ifdef _WIN32
    _aligned_free(p);
#else
    std::free(p);
#endif
}
} // namespace

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmismatched-new-delete" // GCC inlines the free() below, then misses the malloc()
#endif

void* operator new(std::size_t size)
{
    maybeFail();
    void* p = std::malloc(size ? size : 1);
    return p ? p : throw std::bad_alloc();
}
void* operator new(std::size_t size, std::align_val_t align)
{
    maybeFail();
    return alignedAlloc(size, static_cast<std::size_t>(align));
}
// The array forms too: those in a shared libstdc++ (MinGW) do not call the two above.
void* operator new[](std::size_t size) { return ::operator new(size); }
void* operator new[](std::size_t size, std::align_val_t align) { return ::operator new(size, align); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete(void* p, std::align_val_t) noexcept { alignedFree(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { alignedFree(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::align_val_t) noexcept { alignedFree(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { alignedFree(p); }

namespace {

using openal::Channels;
using openal::Hrtf;
using openal::Vec3;

int compared = 0, errors = 0;
constexpr float kNan = std::numeric_limits<float>::quiet_NaN();
constexpr float kInf = std::numeric_limits<float>::infinity();
constexpr float kFar = 1e18f; // the largest coordinate the wrapper takes

// The wrapper's error as C's number; asserts the category and the message on the way.
template <class R>
int alCode(const R& r)
{
    ++compared;
    if (r)
        return AL_NO_ERROR;
    ++errors;
    assert(r.error().code.category() == openal::category());
    assert(r.error().code.value() != AL_NO_ERROR);
    assert(!r.error().message.empty());
    return r.error().code.value();
}
template <class R>
int alcCode(const R& r)
{
    ++compared;
    if (r)
        return ALC_NO_ERROR;
    ++errors;
    assert(r.error().code.category() == openal::alc_category());
    assert(r.error().code.value() != ALC_NO_ERROR);
    assert(!r.error().message.empty());
    return r.error().code.value();
}

// One raw AL call on the current context.
template <class F>
int raw(F f)
{
    alGetError();
    f();
    return alGetError();
}

template <class Sample>
constexpr ALCenum kType = std::is_same_v<Sample, std::uint8_t>   ? ALC_UNSIGNED_BYTE_SOFT
                          : std::is_same_v<Sample, std::int16_t> ? ALC_SHORT_SOFT
                                                                 : ALC_FLOAT_SOFT;

ALCenum rawLayout(int channels)
{
    switch (channels) {
    case 1: return ALC_MONO_SOFT;
    case 2: return ALC_STEREO_SOFT;
    case 4: return ALC_QUAD_SOFT;
    case 6: return ALC_5POINT1_SOFT;
    case 7: return ALC_6POINT1_SOFT;
    case 8: return ALC_7POINT1_SOFT;
    default: return 0;
    }
}

// By name, as a C program would write it: also checks the wrapper's table of formats.
template <class Sample>
ALenum rawFormat(int channels)
{
    std::string name;
    switch (channels) {
    case 1: name = "AL_FORMAT_MONO"; break;
    case 2: name = "AL_FORMAT_STEREO"; break;
    case 4: name = "AL_FORMAT_QUAD"; break;
    case 6: name = "AL_FORMAT_51CHN"; break;
    case 7: name = "AL_FORMAT_61CHN"; break;
    case 8: name = "AL_FORMAT_71CHN"; break;
    default: return 0;
    }
    const bool classic = channels <= 2;
    name += std::is_same_v<Sample, std::uint8_t> ? "8" : std::is_same_v<Sample, std::int16_t> ? "16" : classic ? "_FLOAT32" : "32";
    const ALenum e = alGetEnumValue(name.c_str());
    assert(e != 0 && e != -1);
    return e;
}

// A raw loopback device with a context, made current.
struct RawDevice {
    ALCdevice* device = nullptr;
    ALCcontext* context = nullptr;
    int error = ALC_NO_ERROR;

    RawDevice(int rate, int channels, ALCenum type, ALCint hrtf = ALC_DONT_CARE_SOFT)
    {
        device = alcLoopbackOpenDeviceSOFT(nullptr);
        assert(device);
        const ALCint attributes[] = {ALC_FORMAT_CHANNELS_SOFT, rawLayout(channels), ALC_FORMAT_TYPE_SOFT, type,
                                     ALC_FREQUENCY, rate, ALC_HRTF_SOFT, hrtf, 0};
        context = alcCreateContext(device, attributes);
        if (!context)
            error = alcGetError(device);
        else
            alcMakeContextCurrent(context);
    }
    RawDevice(const RawDevice&) = delete;
    RawDevice& operator=(const RawDevice&) = delete;
    ~RawDevice()
    {
        if (context) {
            alcMakeContextCurrent(nullptr);
            alcDestroyContext(context);
        }
        alcCloseDevice(device);
    }
};

template <class Sample>
std::vector<Sample> tone(std::size_t samples, float frequency)
{
    std::vector<Sample> v(samples);
    for (std::size_t i = 0; i < samples; ++i) {
        const float s = 0.6f * std::sin(static_cast<float>(i) * frequency);
        if constexpr (std::is_same_v<Sample, float>)
            v[i] = s;
        else if constexpr (std::is_same_v<Sample, std::int16_t>)
            v[i] = static_cast<std::int16_t>(s * 32767);
        else
            v[i] = static_cast<std::uint8_t>(128 + s * 127);
    }
    return v;
}

// ---- Error codes ---------------------------------------------------------------------------------

// The tests below cast C's numbers, so they would not notice two swapped names.
template <class E>
constexpr bool is(E name, int c) { return static_cast<int>(name) == c; }
using openal::DistanceModel;
using openal::State;
static_assert(is(State::Initial, AL_INITIAL) && is(State::Playing, AL_PLAYING) && is(State::Paused, AL_PAUSED) &&
              is(State::Stopped, AL_STOPPED));
static_assert(is(DistanceModel::Off, AL_NONE) && is(DistanceModel::Inverse, AL_INVERSE_DISTANCE) &&
              is(DistanceModel::InverseClamped, AL_INVERSE_DISTANCE_CLAMPED) && is(DistanceModel::Linear, AL_LINEAR_DISTANCE) &&
              is(DistanceModel::LinearClamped, AL_LINEAR_DISTANCE_CLAMPED) && is(DistanceModel::Exponent, AL_EXPONENT_DISTANCE) &&
              is(DistanceModel::ExponentClamped, AL_EXPONENT_DISTANCE_CLAMPED));
static_assert(is(openal::errc::invalid_name, AL_INVALID_NAME) && is(openal::errc::invalid_enum, AL_INVALID_ENUM) &&
              is(openal::errc::invalid_value, AL_INVALID_VALUE) && is(openal::errc::invalid_operation, AL_INVALID_OPERATION) &&
              is(openal::errc::out_of_memory, AL_OUT_OF_MEMORY));
static_assert(is(openal::alc_errc::invalid_device, ALC_INVALID_DEVICE) && is(openal::alc_errc::invalid_context, ALC_INVALID_CONTEXT) &&
              is(openal::alc_errc::invalid_enum, ALC_INVALID_ENUM) && is(openal::alc_errc::invalid_value, ALC_INVALID_VALUE) &&
              is(openal::alc_errc::out_of_memory, ALC_OUT_OF_MEMORY));

void testErrors()
{
    const RawDevice c(48000, 2, ALC_FLOAT_SOFT); // alGetString needs a context
    for (const int code : {AL_NO_ERROR, AL_INVALID_NAME, AL_INVALID_ENUM, AL_INVALID_VALUE, AL_INVALID_OPERATION, AL_OUT_OF_MEMORY})
        assert(openal::category().message(code) == alGetString(code));
    for (const int code : {ALC_NO_ERROR, ALC_INVALID_DEVICE, ALC_INVALID_CONTEXT, ALC_INVALID_ENUM, ALC_INVALID_VALUE, ALC_OUT_OF_MEMORY})
        assert(openal::alc_category().message(code) == alcGetString(nullptr, code));
    assert(openal::category().message(1) == "Unknown OpenAL error 1");
    assert(openal::alc_category().message(1) == "Unknown OpenAL ALC error 1");
    assert(std::string_view(openal::category().name()) != openal::alc_category().name());

    // The same number (0xA001) in both, never equal.
    const std::error_code al = openal::errc::invalid_name, alc = openal::alc_errc::invalid_device;
    assert(al.value() == alc.value());
    assert(al != alc && al != openal::alc_errc::invalid_device && alc != openal::errc::invalid_name);
    assert(al == openal::errc::invalid_name && alc == openal::alc_errc::invalid_device);
    assert(std::error_code(openal::errc::invalid_value) != openal::alc_errc::invalid_value);
    assert(std::error_code(openal::errc::out_of_memory) != openal::alc_errc::out_of_memory);

    try {
        openal::orThrow(openal::Buffer::create(openal::orThrow(openal::Context::create(openal::orThrow(
            openal::LoopbackDevice<float>::open(48000, Channels::Mono)))), std::vector<float>(3), Channels::Stereo, 48000));
        assert(false);
    } catch (const std::system_error& e) {
        assert(e.code() == openal::errc::invalid_value);
        assert(std::string_view(e.what()) == "Invalid Value");
    }
    try {
        openal::orThrow(openal::LoopbackDevice<float>::open(1, Channels::Mono));
        assert(false);
    } catch (const std::system_error& e) {
        assert(e.code() == openal::alc_errc::invalid_value);
        assert(std::string_view(e.what()).find("bad sample rate") != std::string_view::npos);
    }
}

// ---- Devices and contexts ------------------------------------------------------------------------

template <class Sample>
void testLoopbackOpen()
{
    for (const int rate : {INT_MIN, -1, 0, 1, 7999, 8000, 44100, 48000, 192000, 192001, INT_MAX})
        for (const int channels : {-1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, INT_MAX}) {
            const RawDevice c(rate, channels, kType<Sample>);
            auto d = openal::LoopbackDevice<Sample>::open(rate, static_cast<Channels>(channels));
            assert(alcCode(d) == c.error);
            if (!d)
                continue;
            assert(d->name() == alcGetString(c.device, ALC_ALL_DEVICES_SPECIFIER));
            const auto context = openal::Context::create(*d);
            assert(context);
            for (const int what : {ALC_FREQUENCY, ALC_FORMAT_CHANNELS_SOFT, ALC_FORMAT_TYPE_SOFT, ALC_HRTF_SOFT}) {
                int a = -1, b = -2;
                alcGetIntegerv(c.device, what, 1, &a);
                alcGetIntegerv(d->native(), what, 1, &b);
                assert(a == b);
            }
        }
}

void testHrtf()
{
    for (const int channels : {1, 2, 4})
        for (const Hrtf h : {Hrtf::Auto, Hrtf::Off, Hrtf::On}) {
            const RawDevice c(48000, channels, ALC_FLOAT_SOFT, static_cast<ALCint>(h));
            const auto d = openal::orThrow(openal::LoopbackDevice<float>::open(48000, static_cast<Channels>(channels), h));
            ALCint on = -1;
            alcGetIntegerv(c.device, ALC_HRTF_SOFT, 1, &on);
            assert(d.hrtf() == (on == ALC_TRUE)); // before the first context
            const auto context = openal::orThrow(openal::Context::create(d));
            assert(d.hrtf() == (on == ALC_TRUE));
            if (h != Hrtf::Auto)
                assert(d.hrtf() == (h == Hrtf::On && channels == 2));
        }
}

// Only the silent "null" driver is allowed here (see main).
void testDevice()
{
    std::vector<std::string> names;
    for (const char* p = alcGetString(nullptr, ALC_ALL_DEVICES_SPECIFIER); *p; p += std::strlen(p) + 1)
        names.emplace_back(p);
    assert(openal::Device::names() == names);
    assert(names.size() == 1 && names[0].find("No Output") != std::string::npos);

    // Difference 7: C is content with a device that plays nowhere.
    ALCdevice* c = alcOpenDevice(nullptr);
    assert(c && names[0] == alcGetString(c, ALC_ALL_DEVICES_SPECIFIER));
    alcCloseDevice(c);
    const auto none = openal::Device::open();
    assert(alcCode(none) == ALC_INVALID_VALUE);
    assert(none.error().message.find("no usable sound system") != std::string::npos ||
           none.error().message.find("found no usable") != std::string::npos);
    assert(alcCode(openal::Device::open("OpenAL Soft")) == ALC_INVALID_VALUE); // C's other name for the default device

    for (const char* name : {"no such device", "No Output ", "no output", "\xff\xfe"}) {
        assert(!alcOpenDevice(name));
        const int error = alcGetError(nullptr);
        assert(error == ALC_INVALID_VALUE);
        assert(alcCode(openal::Device::open(name)) == error);
    }
    assert(alcCode(openal::Device::open(std::string_view("No Output\0x", 11))) == ALC_INVALID_VALUE);

    for (const std::string& name : {names[0], std::string("No Output")})
        for (const Hrtf h : {Hrtf::Auto, Hrtf::Off, Hrtf::On}) {
            auto d = openal::orThrow(openal::Device::open(name, h));
            assert(d.name() == names[0]);
            const auto context = openal::orThrow(openal::Context::create(d));
            const auto second = openal::orThrow(openal::Context::create(d)); // while the first one runs
            if (h != Hrtf::Auto)
                assert(d.hrtf() == (h == Hrtf::On));
            auto s = openal::orThrow(openal::Source::create(context));
            const auto b = openal::orThrow(openal::Buffer::create(context, tone<float>(48000, 0.05f), Channels::Mono, 48000));
            openal::orThrow(s.setBuffer(b));
            openal::orThrow(s.setLooping(true));
            openal::orThrow(s.play());
            assert(openal::orThrow(s.state()) == openal::State::Playing);
        } // everything goes while it plays
}

// Difference 1.
void testStaleErrors()
{
    assert(!alcOpenDevice("no such device")); // leaves ALC_INVALID_VALUE for the whole process
    auto d = openal::orThrow(openal::LoopbackDevice<float>::open(48000, Channels::Stereo));

    ALCint i = 0;
    alcGetIntegerv(d.native(), 12345, 1, &i); // leaves ALC_INVALID_ENUM on the device
    const auto context = openal::orThrow(openal::Context::create(d));
    auto s = openal::orThrow(openal::Source::create(context));
    ALCcontext* const c = context.native();

    const auto stale = [&] { alSourcefDirect(c, 9999, AL_GAIN, 1.0f); }; // leaves AL_INVALID_NAME
    stale();
    assert(alCode(s.setGain(1.0f)) == AL_NO_ERROR);
    stale();
    assert(alCode(s.setGain(-1.0f)) == AL_INVALID_VALUE);
    assert(alCode(s.setGain(1.0f)) == AL_NO_ERROR);
    stale();
    assert(alCode(context.listener().setGain(-1.0f)) == AL_INVALID_VALUE);
    stale();
    assert(alCode(openal::Buffer::create(context, std::vector<float>(2), Channels::Mono, 1)) == AL_NO_ERROR);
    stale();
    assert(alCode(openal::Source::create(context)) == AL_NO_ERROR);
    stale();
    assert(openal::orThrow(s.state()) == openal::State::Initial);
    stale();
    assert(openal::orThrow(s.unqueue()) == 0);

    // The process-wide error of C is not reported for the device, nor the other way round.
    assert(!alcOpenDevice("no such device"));
    assert(alcCode(openal::LoopbackDevice<float>::open(48000, static_cast<Channels>(3))) == ALC_INVALID_VALUE);
    assert(alcCode(openal::LoopbackDevice<float>::open(48000, Channels::Quad)) == ALC_NO_ERROR);
}

// ---- Buffers -------------------------------------------------------------------------------------

template <class Sample>
void testBuffers()
{
    const RawDevice c(48000, 2, ALC_FLOAT_SOFT);
    const auto d = openal::orThrow(openal::LoopbackDevice<float>::open(48000, Channels::Stereo));
    const auto context = openal::orThrow(openal::Context::create(d));
    const std::vector<Sample> data = tone<Sample>(64, 0.3f);
    for (const int channels : {-1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9})
        for (const int rate : {INT_MIN, -1, 0, 1, 8000, 48000, INT_MAX})
            for (const std::size_t samples : {0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 14, 15, 16, 42, 56, 64}) {
                ALuint id = 0;
                alGenBuffers(1, &id);
                const int error = raw([&] {
                    alBufferData(id, rawFormat<Sample>(channels), samples ? data.data() : nullptr,
                                 static_cast<ALsizei>(samples * sizeof(Sample)), rate);
                });
                const auto b = openal::Buffer::create(
                    context, openal::span<const Sample>(data.data(), samples), static_cast<Channels>(channels), rate);
                assert(alCode(b) == error);
                if (b)
                    for (const int what : {AL_SIZE, AL_FREQUENCY, AL_BITS, AL_CHANNELS, AL_SAMPLE_LENGTH_SOFT}) {
                        int x = -1, y = -2;
                        alGetBufferi(id, what, &x);
                        alGetBufferiDirect(context.native(), b->id(), what, &y);
                        assert(x == y && x >= 0);
                    }
                alDeleteBuffers(1, &id);
            }

    // Difference 5. The spans are only measured, never read. The last one wraps to 4 samples, which C would take.
    const std::size_t most = INT_MAX / sizeof(Sample);
    for (const std::size_t samples : {most + 1, std::numeric_limits<std::size_t>::max() / sizeof(Sample) / 2,
                                      (std::size_t{UINT_MAX} + 1) / sizeof(Sample) + 4})
        assert(alCode(openal::Buffer::create(context, openal::span<const Sample>(data.data(), samples), Channels::Mono,
                                             48000)) == AL_INVALID_VALUE);

    // From the containers people have at hand.
    const Sample array[4] = {};
    std::vector<Sample> changeable(4);
    assert(openal::Buffer::create(context, array, Channels::Stereo, 48000));
    assert(openal::Buffer::create(context, changeable, Channels::Stereo, 48000));
    // Nothing was left behind by the failed ones: the last buffer took the lowest id again.
    assert(openal::orThrow(openal::Buffer::create(context, array, Channels::Mono, 48000)).id() == 1);
}

// ---- The same random calls, good and bad, on the raw API and on the wrapper ----------------------

struct Sound {
    int channels, rate;
    std::vector<float> samples;
};

std::vector<Sound> sounds()
{
    return {{1, 48000, tone<float>(3000, 0.05f)},  {1, 48000, tone<float>(700, 0.11f)},  {1, 48000, {}},
            {1, 48000, tone<float>(1, 0.5f)},      {1, 22050, tone<float>(2500, 0.07f)}, {2, 48000, tone<float>(4000, 0.02f)},
            {6, 44100, tone<float>(6 * 900, 0.03f)}};
}

template <class Sample>
struct RawWorld {
    RawDevice d;
    std::vector<ALuint> buffers;
    ALuint sources[2] = {};

    RawWorld(int channels, const std::vector<Sound>& all) : d(48000, channels, kType<Sample>, ALC_FALSE)
    {
        for (const Sound& s : all) {
            ALuint id = 0;
            alGenBuffers(1, &id);
            alBufferData(id, rawFormat<float>(s.channels), s.samples.data(), static_cast<ALsizei>(s.samples.size() * 4), s.rate);
            buffers.push_back(id);
        }
        alGenSources(2, sources);
        assert(alGetError() == AL_NO_ERROR);
    }
    ~RawWorld()
    {
        alDeleteSources(2, sources);
        alDeleteBuffers(static_cast<ALsizei>(buffers.size()), buffers.data());
        assert(alGetError() == AL_NO_ERROR);
    }
};

template <class Sample>
struct CppWorld {
    openal::LoopbackDevice<Sample> d;
    openal::Context context;
    std::vector<openal::Buffer> buffers;
    std::vector<openal::Source> sources;

    CppWorld(int channels, const std::vector<Sound>& all)
        : d(openal::orThrow(openal::LoopbackDevice<Sample>::open(48000, static_cast<Channels>(channels), Hrtf::Off))),
          context(openal::orThrow(openal::Context::create(d)))
    {
        for (const Sound& s : all)
            buffers.push_back(openal::orThrow(openal::Buffer::create(context, s.samples, static_cast<Channels>(s.channels), s.rate)));
        for (int i = 0; i < 2; ++i)
            sources.push_back(openal::orThrow(openal::Source::create(context)));
    }
};

template <class Sample>
void testRandomCalls(int channels, unsigned seed, int steps)
{
    const std::vector<Sound> all = sounds();
    RawWorld<Sample> c(channels, all);
    CppWorld<Sample> w(channels, all);
    ALCcontext* const current = alcGetCurrentContext();
    std::mt19937 random(seed);
    const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    const auto number = [&] {
        constexpr float values[] = {0.0f, 0.25f, 0.5f, 1.0f, 1.5f, 2.0f, 3.0f, 10.0f, -0.0f, -1.0f, -4.0f, kFar, kNan, kInf, -kInf};
        const int n = pick(45);
        return n < 15 ? values[n] : static_cast<float>(pick(2000)) / 500.0f;
    };
    constexpr ALenum models[] = {AL_NONE, AL_INVERSE_DISTANCE, AL_INVERSE_DISTANCE_CLAMPED, AL_LINEAR_DISTANCE,
                                 AL_LINEAR_DISTANCE_CLAMPED, AL_EXPONENT_DISTANCE, AL_EXPONENT_DISTANCE_CLAMPED, 1, -1};
    std::vector<Sample> expected, got;
    std::size_t loud = 0;

    for (int step = 0; step < steps; ++step) {
        const int i = pick(2);
        const ALuint id = c.sources[i];
        openal::Source& s = w.sources[static_cast<std::size_t>(i)];
        const float x = number(), y = number(), z = number();
        int a = 0, b = 0;
        switch (pick(24)) {
        case 0:
        case 1:
        case 2: a = raw([&] { alSourcePlay(id); }), b = alCode(s.play()); break;
        case 3: a = raw([&] { alSourcePause(id); }), b = alCode(s.pause()); break;
        case 4: a = raw([&] { alSourceStop(id); }), b = alCode(s.stop()); break;
        case 5:
        case 6: {
            const auto n = static_cast<std::size_t>(pick(static_cast<int>(all.size())));
            a = raw([&] { alSourcei(id, AL_BUFFER, static_cast<ALint>(c.buffers[n])); }), b = alCode(s.setBuffer(w.buffers[n]));
            break;
        }
        case 7: a = raw([&] { alSourcei(id, AL_BUFFER, 0); }), b = alCode(s.clearBuffers()); break;
        case 8:
        case 9:
        case 10: {
            const auto n = static_cast<std::size_t>(pick(static_cast<int>(all.size())) * pick(2)); // often the same format
            a = raw([&] { alSourceQueueBuffers(id, 1, &c.buffers[n]); }), b = alCode(s.queue(w.buffers[n]));
            break;
        }
        case 11:
        case 12: {
            ALint played = 0;
            a = raw([&] {
                alGetSourcei(id, AL_BUFFERS_PROCESSED, &played);
                std::vector<ALuint> ids(static_cast<std::size_t>(played) + 1);
                alSourceUnqueueBuffers(id, played, ids.data());
            });
            const auto n = s.unqueue();
            b = alCode(n);
            assert(!n || *n == played);
            break;
        }
        case 13: {
            const bool on = pick(3) == 0;
            a = raw([&] { alSourcei(id, AL_LOOPING, on); }), b = alCode(s.setLooping(on));
            break;
        }
        case 14: {
            const bool on = pick(2) == 0;
            a = raw([&] { alSourcei(id, AL_SOURCE_RELATIVE, on); }), b = alCode(s.setRelative(on));
            break;
        }
        case 15: a = raw([&] { alSourcef(id, AL_GAIN, x); }), b = alCode(s.setGain(x)); break;
        case 16: a = raw([&] { alSourcef(id, AL_PITCH, x); }), b = alCode(s.setPitch(x)); break;
        case 17: a = raw([&] { alSource3f(id, AL_POSITION, x, y, z); }), b = alCode(s.setPosition({x, y, z})); break;
        case 18: a = raw([&] { alSource3f(id, AL_VELOCITY, x, y, z); }), b = alCode(s.setVelocity({x, y, z})); break;
        case 19: {
            const int which = pick(3);
            a = raw([&] { alSourcef(id, which == 0 ? AL_REFERENCE_DISTANCE : which == 1 ? AL_MAX_DISTANCE : AL_ROLLOFF_FACTOR, x); });
            b = alCode(which == 0 ? s.setReferenceDistance(x) : which == 1 ? s.setMaxDistance(x) : s.setRolloffFactor(x));
            break;
        }
        case 20: {
            const int which = pick(3);
            a = raw([&] {
                if (which == 0)
                    alListenerf(AL_GAIN, x);
                else
                    alListener3f(which == 1 ? AL_POSITION : AL_VELOCITY, x, y, z);
            });
            auto l = w.context.listener();
            b = alCode(which == 0 ? l.setGain(x) : which == 1 ? l.setPosition({x, y, z}) : l.setVelocity({x, y, z}));
            break;
        }
        case 21: {
            const float v[] = {x, y, z, z, x, y};
            a = raw([&] { alListenerfv(AL_ORIENTATION, v); }), b = alCode(w.context.listener().setOrientation({x, y, z}, {z, x, y}));
            break;
        }
        case 22: {
            const ALenum m = models[pick(9)];
            a = raw([&] { alDistanceModel(m); }), b = alCode(w.context.setDistanceModel(static_cast<openal::DistanceModel>(m)));
            break;
        }
        case 23: { // difference 4: C refuses a buffer in use, the wrapper's handle just goes
            const auto n = static_cast<std::size_t>(pick(static_cast<int>(all.size())));
            const ALuint old = w.buffers[n].id();
            const bool inUse = raw([&] { alDeleteBuffers(1, &c.buffers[n]); }) == AL_INVALID_OPERATION;
            if (inUse)
                break; // and the wrapper keeps its own too, or the ids below would drift apart
            w.buffers[n] = w.buffers[n == 0 ? 1 : 0];
            assert(!alIsBufferDirect(w.context.native(), old));
            const Sound& sound = all[n];
            alGenBuffers(1, &c.buffers[n]);
            alBufferData(c.buffers[n], rawFormat<float>(sound.channels), sound.samples.data(),
                         static_cast<ALsizei>(sound.samples.size() * 4), sound.rate);
            w.buffers[n] = openal::orThrow(
                openal::Buffer::create(w.context, sound.samples, static_cast<Channels>(sound.channels), sound.rate));
            break;
        }
        }
        assert(a == b);

        for (std::size_t k = 0; k < 2; ++k) {
            ALint state = 0;
            alGetSourcei(c.sources[k], AL_SOURCE_STATE, &state);
            assert(static_cast<int>(openal::orThrow(w.sources[k].state())) == state);
            for (const int what : {AL_BUFFERS_QUEUED, AL_BUFFERS_PROCESSED, AL_SOURCE_TYPE, AL_LOOPING, AL_SOURCE_RELATIVE, AL_SAMPLE_OFFSET}) {
                ALint p = -1, q = -2;
                alGetSourcei(c.sources[k], what, &p);
                alGetSourceiDirect(w.context.native(), w.sources[k].id(), what, &q);
                assert(p == q);
            }
        }

        const auto frames = static_cast<std::size_t>(pick(3) == 0 ? pick(1500) : pick(50));
        expected.assign(frames * static_cast<std::size_t>(channels), Sample{});
        got = expected;
        alcRenderSamplesSOFT(c.d.device, expected.data(), static_cast<ALCsizei>(frames));
        assert(alcCode(w.d.render(got)) == alcGetError(c.d.device));
        assert(got.empty() || std::memcmp(expected.data(), got.data(), got.size() * sizeof(Sample)) == 0);
        loud += static_cast<std::size_t>(std::count_if(got.begin(), got.end(), [](Sample v) {
            return std::is_same_v<Sample, float> ? std::abs(static_cast<float>(v)) > 0.01f
                   : std::is_same_v<Sample, std::int16_t> ? std::abs(static_cast<int>(v)) > 300 : std::abs(static_cast<int>(v) - 128) > 3;
        }));
        assert(alcGetCurrentContext() == current);
    }
    assert(loud > 1000); // the comparison was not about silence
}

// ---- render() ------------------------------------------------------------------------------------

template <class Sample>
void testRender()
{
    constexpr Sample mark = 77;
    constexpr Sample silence = std::is_same_v<Sample, std::uint8_t> ? 128 : 0;
    for (const int channels : {1, 2, 4, 6, 7, 8}) {
        auto d = openal::orThrow(openal::LoopbackDevice<Sample>::open(48000, static_cast<Channels>(channels), Hrtf::Off));
        const auto n = static_cast<std::size_t>(channels);
        std::optional<openal::Context> context;
        for (int round = 0; round < 3; ++round) { // before, with and after a context; difference 6 is about the first
            if (round == 1)
                context = openal::orThrow(openal::Context::create(d));
            if (round == 2)
                context.reset();
            std::vector<Sample> out(n * 1000 + 100, mark);
            assert(alcCode(d.render(openal::span<Sample>(out.data(), n * 1000))) == ALC_NO_ERROR);
            for (std::size_t i = 0; i < out.size(); ++i) // the integer formats are dithered: one step off is silence too
                assert(i < n * 1000 ? std::abs(static_cast<float>(out[i]) - static_cast<float>(silence)) <= 1.0f : out[i] == mark);
            for (std::size_t bad = 1; bad < n; ++bad)
                assert(alcCode(d.render(openal::span<Sample>(out.data(), n * 10 + bad))) == ALC_INVALID_VALUE);
            assert(alcCode(d.render(openal::span<Sample>())) == ALC_NO_ERROR);
            assert(alcCode(d.render(openal::span<Sample>(out.data(), n * (static_cast<std::size_t>(INT_MAX) + 1)))) == ALC_INVALID_VALUE);
        }
    }
}

// ---- Streaming -----------------------------------------------------------------------------------

// The streaming loop of README.md, where wait() is a sleep. Here the "sound card" is render(). Chunk k holds the value
// k / 100. nextChunk() is late once, by more than the queue holds: silence then, but nothing is heard twice or lost.
void testStreaming()
{
    auto device = openal::orThrow(openal::LoopbackDevice<float>::open(44100, Channels::Mono, Hrtf::Off));
    const auto context = openal::orThrow(openal::Context::create(device));
    auto source = openal::orThrow(openal::Source::create(context));
    constexpr int chunks = 12;
    constexpr std::size_t length = 4410;
    std::vector<float> heard;
    const auto play = [&](std::size_t frames) {
        std::vector<float> out(frames);
        openal::orThrow(device.render(out));
        heard.insert(heard.end(), out.begin(), out.end());
    };
    const auto wait = [&] { play(882); };
    int made = 0;
    const auto nextChunk = [&] {
        if (made == 6)
            play(10 * length);
        return made == chunks ? std::vector<float>() : std::vector<float>(length, static_cast<float>(++made) / 100);
    };

    int queued = 0;
    for (std::vector<float> chunk; !(chunk = nextChunk()).empty();) {
        while ((queued -= openal::orThrow(source.unqueue())) == 4)
            wait();
        const auto buffer = openal::orThrow(openal::Buffer::create(context, chunk, Channels::Mono, 44100));
        openal::orThrow(source.queue(buffer));
        ++queued;
        if (openal::orThrow(source.state()) != State::Playing) {
            openal::orThrow(source.clearBuffers());
            openal::orThrow(source.queue(buffer));
            queued = 1;
            openal::orThrow(source.play());
        }
    }
    while (openal::orThrow(source.state()) == State::Playing)
        wait();

    std::vector<int> order; // of the chunks, 0 is silence
    for (std::size_t from = 0, to = 0; from < heard.size(); from = to) {
        const auto chunkAt = [&](std::size_t i) { return std::lround(heard[i] * 100); };
        while (to < heard.size() && chunkAt(to) == chunkAt(from))
            ++to;
        if (to - from < length / 4)
            continue; // the fade described below
        order.push_back(static_cast<int>(chunkAt(from)));
        // The whole chunk, once. When the sound stops, C holds the last sample to the end of a block of 1024, then fades it.
        assert(order.back() == 0 || (to - from >= length && to - from < length + 1100));
    }
    assert((order == std::vector<int>{1, 2, 3, 4, 5, 6, 0, 7, 8, 9, 10, 11, 12}));
}

// ---- Lifetime ------------------------------------------------------------------------------------

bool deviceIsOpen(ALCdevice* d) // C compares the pointer with its list, so a closed one is fine
{
    alcGetError(nullptr);
    return alcGetString(d, ALC_ALL_DEVICES_SPECIFIER) != nullptr;
}

// Every order of destruction, while the source plays.
void testLifetime()
{
    std::array<int, 4> order{0, 1, 2, 3};
    do {
        std::optional<openal::LoopbackDevice<float>> d(openal::orThrow(openal::LoopbackDevice<float>::open(48000, Channels::Mono)));
        std::optional<openal::Context> context(openal::orThrow(openal::Context::create(*d)));
        std::optional<openal::Buffer> b(openal::orThrow(openal::Buffer::create(*context, tone<float>(9000, 0.1f), Channels::Mono, 48000)));
        std::optional<openal::Source> s(openal::orThrow(openal::Source::create(*context)));
        openal::orThrow(s->setBuffer(*b));
        openal::orThrow(s->play());
        std::vector<float> out(100);
        openal::orThrow(d->render(out));

        ALCdevice* const rawDevice = d->native();
        ALCcontext* const rawContext = context->native();
        const ALuint buffer = b->id(), source = s->id();
        std::array<bool, 4> gone{};
        for (const int what : order) {
            what == 0 ? d.reset() : what == 1 ? context.reset() : what == 2 ? b.reset() : s.reset();
            gone[static_cast<std::size_t>(what)] = true;
            const bool contextUsed = !gone[1] || !gone[2] || !gone[3];
            assert(deviceIsOpen(rawDevice) == (contextUsed || !gone[0]));
            if (!contextUsed)
                continue;
            assert(alIsSourceDirect(rawContext, source) == !gone[3]);
            assert(alIsBufferDirect(rawContext, buffer) == (!gone[2] || !gone[3]));
            if (!gone[3])
                assert(openal::orThrow(s->state()) == openal::State::Playing);
            if (!gone[0])
                openal::orThrow(d->render(out));
        }
    } while (std::next_permutation(order.begin(), order.end()));
}

// Difference 4, for setBuffer and for a queue.
void testBufferInUse()
{
    auto d = openal::orThrow(openal::LoopbackDevice<float>::open(48000, Channels::Mono));
    const auto context = openal::orThrow(openal::Context::create(d));
    auto s = openal::orThrow(openal::Source::create(context));
    const auto alive = [&](ALuint id) { return alIsBufferDirect(context.native(), id) == AL_TRUE; };
    const auto make = [&] { return openal::orThrow(openal::Buffer::create(context, std::vector<float>(100, 0.5f), Channels::Mono, 48000)); };

    ALuint first = 0, second = 0;
    {
        const auto a = make(), b = make();
        first = a.id(), second = b.id();
        openal::orThrow(s.setBuffer(a));
        openal::orThrow(s.setBuffer(b));
        openal::orThrow(s.setBuffer(a));
    }
    assert(alive(first) && !alive(second));
    openal::orThrow(s.play());
    assert(alCode(s.clearBuffers()) == AL_INVALID_OPERATION && alive(first));
    assert(alCode(s.setBuffer(make())) == AL_INVALID_OPERATION);
    assert(alive(first) && !alive(second)); // the refused buffer had taken the id `second` again, and is gone
    openal::orThrow(s.stop());
    openal::orThrow(s.clearBuffers());
    assert(!alive(first));

    std::vector<ALuint> ids;
    for (int i = 0; i < 5; ++i) {
        const auto b = make();
        ids.push_back(b.id());
        openal::orThrow(s.queue(b));
    }
    openal::orThrow(s.play());
    std::vector<float> out(250);
    openal::orThrow(d.render(out));
    assert(openal::orThrow(s.unqueue()) == 2);
    assert(!alive(ids[0]) && !alive(ids[1]) && alive(ids[2]) && alive(ids[3]) && alive(ids[4]));
    assert(alCode(s.queue(openal::orThrow(openal::Buffer::create(context, std::vector<float>(100), Channels::Mono, 8000)))) ==
           AL_INVALID_OPERATION);
    s = openal::orThrow(openal::Source::create(context)); // assignment frees the old source and its queue
    assert(!alive(ids[2]) && !alive(ids[3]) && !alive(ids[4]));
}

// Difference 3.
void testOtherDevice()
{
    const auto d1 = openal::orThrow(openal::LoopbackDevice<float>::open(48000, Channels::Mono));
    const auto d2 = openal::orThrow(openal::LoopbackDevice<float>::open(48000, Channels::Mono));
    const auto c1 = openal::orThrow(openal::Context::create(d1)), c2 = openal::orThrow(openal::Context::create(d2));
    const std::vector<float> samples(10);
    const auto b1 = openal::orThrow(openal::Buffer::create(c1, samples, Channels::Mono, 48000));
    const auto b2 = openal::orThrow(openal::Buffer::create(c2, samples, Channels::Mono, 48000));
    assert(b1.id() == b2.id());
    auto s = openal::orThrow(openal::Source::create(c2));
    assert(alCode(s.setBuffer(b1)) == AL_INVALID_NAME);
    assert(alCode(s.queue(b1)) == AL_INVALID_NAME);
    assert(alCode(s.queue(b2)) == AL_NO_ERROR);

    // Another context of the same device may use it, also when the first context is gone.
    std::optional<openal::Context> first(openal::orThrow(openal::Context::create(d1)));
    const auto shared = openal::orThrow(openal::Buffer::create(*first, samples, Channels::Mono, 48000));
    first.reset();
    auto s1 = openal::orThrow(openal::Source::create(c1));
    assert(alCode(s1.setBuffer(shared)) == AL_NO_ERROR);
}

// Difference 9.
void testMovedFrom()
{
    auto d = openal::orThrow(openal::LoopbackDevice<float>::open(48000, Channels::Mono));
    auto context = openal::orThrow(openal::Context::create(d));
    const std::vector<float> samples(10);
    auto b = openal::orThrow(openal::Buffer::create(context, samples, Channels::Mono, 48000));
    auto s = openal::orThrow(openal::Source::create(context));
    auto s2 = openal::orThrow(openal::Source::create(context));

    const openal::Buffer b2 = std::move(b);
    assert(b.id() == 0 && b2.id() != 0);
    assert(alCode(s.setBuffer(b)) == AL_INVALID_NAME); // not clearBuffers(), which AL_BUFFER 0 would be in C
    assert(alCode(s.queue(b)) == AL_INVALID_NAME);
    const openal::Source s3 = std::move(s);
    assert(s.id() == 0 && s3.id() != 0);
    for (const auto& r : {s.play(), s.pause(), s.stop(), s.setGain(1), s.setBuffer(b2), s.clearBuffers(), s.queue(b2)})
        assert(alCode(r) == AL_INVALID_NAME);
    assert(alCode(s.state()) == AL_INVALID_NAME && alCode(s.unqueue()) == AL_INVALID_NAME);

    const openal::Context context2 = std::move(context);
    assert(!context.native() && context2.native());
    assert(alcCode(openal::Source::create(context)) == ALC_INVALID_CONTEXT);
    assert(alcCode(openal::Buffer::create(context, samples, Channels::Mono, 48000)) == ALC_INVALID_CONTEXT);
    assert(alcCode(context.setDistanceModel(DistanceModel::Off)) == ALC_INVALID_CONTEXT);
    assert(alcCode(context.listener().setPosition({})) == ALC_INVALID_CONTEXT);
    assert(alcCode(context.listener().setOrientation({}, {})) == ALC_INVALID_CONTEXT);

    auto d2 = std::move(d);
    std::vector<float> out(10);
    assert(!d.native() && d.name().empty() && !d.hrtf());
    assert(alcCode(d.render(out)) == ALC_INVALID_DEVICE);
    assert(alcCode(openal::Context::create(d)) == ALC_INVALID_DEVICE);
    assert(d2.render(out));

    // An assignment through the base class cannot change the format render() was made for.
    std::vector<float> small(11, 77.0f);
    const auto wide = openal::orThrow(openal::LoopbackDevice<float>::open(48000, Channels::Surround71));
    static_cast<openal::Device&>(d2) = wide;
    assert(d2.render(openal::span<float>(small.data(), 10)) && small[10] == 77.0f);

    static_assert(!std::is_copy_constructible_v<openal::Source> && std::is_nothrow_move_constructible_v<openal::Source>);
}

// Difference 8, the loudness: a constant 0.5 from the right, so no output may be louder than that. set() may change the
// scene before it plays. Returns the last frame, left and right.
template <class Set>
std::array<float, 2> lastFrame(Set set)
{
    auto d = openal::orThrow(openal::LoopbackDevice<float>::open(48000, Channels::Stereo, Hrtf::Off));
    const auto context = openal::orThrow(openal::Context::create(d));
    auto s = openal::orThrow(openal::Source::create(context));
    openal::orThrow(s.setBuffer(openal::orThrow(openal::Buffer::create(context, std::vector<float>(48000, 0.5f), Channels::Mono, 48000))));
    openal::orThrow(s.setPosition({100, 0, 0}));
    set(context, s);
    openal::orThrow(s.play());
    std::vector<float> out(2 * 4800);
    openal::orThrow(d.render(out));
    return {out[out.size() - 2], out.back()};
}

void testFarAway()
{
    // "No fall with distance", from one corner of the allowed space to the other.
    const auto noFall = [](openal::Context c, openal::Source& s) {
        openal::orThrow(c.setDistanceModel(DistanceModel::Linear));
        openal::orThrow(s.setRolloffFactor(0));
    };
    const auto near = lastFrame(noFall);
    const auto far = lastFrame([&](const openal::Context& c, openal::Source& s) {
        noFall(c, s);
        openal::orThrow(s.setPosition({kFar, kFar, kFar}));
        openal::orThrow(c.listener().setPosition({-kFar, -kFar, -kFar}));
    });
    const auto rawFar = lastFrame([&](const openal::Context& c, openal::Source& s) {
        noFall(c, s);
        alSource3fDirect(c.native(), s.id(), AL_POSITION, 2e19f, 0, 0);
    });
    assert(near[1] > 0.4f && near[1] <= 0.51f && far[1] > 0.2f && far[1] <= 0.51f && far[0] <= 0.51f);
    assert(rawFar[1] > 100); // C

    const auto orientation = [](float length) {
        return lastFrame([=](const openal::Context& c, openal::Source&) {
            const float v[] = {0, 0, -length, 0, length, 0};
            alListenerfvDirect(c.native(), AL_ORIENTATION, v);
        });
    };
    const auto turned = lastFrame([](const openal::Context& c, openal::Source&) {
        openal::orThrow(c.listener().setOrientation({0, 0, -kFar}, {0, kFar, 0}));
    });
    const auto unit = orientation(1);
    const bool same = std::fabs(turned[0] - unit[0]) < 1e-6f && std::fabs(turned[1] - unit[1]) < 1e-6f; // rounding only
    if (!same)
        std::fprintf(stderr, "length 1e18: %g %g, length 1: %g %g\n", turned[0], turned[1], unit[0], unit[1]);
    assert(same && turned[0] < 1e-6f && turned[1] > 0.004f && turned[1] < 0.006f);
    assert(orientation(2e19f)[0] > 0.2f); // C: as if the source, 100 m to the right, were inside the head
}

// Difference 8, safety. Whatever finite numbers the setters take, render() comes back, and safely.
void testHugeNumbers()
{
    constexpr float most = std::numeric_limits<float>::max();
    for (const Hrtf hrtf : {Hrtf::On, Hrtf::Off}) {
        auto d = openal::orThrow(openal::LoopbackDevice<float>::open(48000, Channels::Stereo, hrtf));
        const auto context = openal::orThrow(openal::Context::create(d));
        auto listener = context.listener();
        auto s = openal::orThrow(openal::Source::create(context));
        openal::orThrow(s.setBuffer(openal::orThrow(openal::Buffer::create(context, tone<float>(5000, 0.1f), Channels::Mono, 48000))));
        openal::orThrow(s.setLooping(true));
        for (const float x : {most, -most, 1.01f * kFar, kInf, kNan})
            for (const Vec3 v : {Vec3{x, 0, 0}, Vec3{0, x, 0}, Vec3{0, 0, x}, Vec3{x, x, x}})
                for (const auto& r : {s.setPosition(v), s.setVelocity(v), listener.setPosition(v), listener.setVelocity(v),
                                      listener.setOrientation(v, {0, 1, 0}), listener.setOrientation({0, 0, -1}, v)})
                    assert(alCode(r) == AL_INVALID_VALUE);

        std::mt19937 random(7);
        const auto number = [&](float limit) {
            const float values[] = {0, 1e-45f, 1e-20f, 0.7f, 1, 3, 1e10f, 1e20f, limit / 3, limit};
            const float x = values[random() % 10];
            return random() % 2 ? x : -x;
        };
        const auto vec = [&](float limit) { return Vec3{number(limit), number(limit), number(limit)}; };
        std::vector<float> out(2 * 256);
        for (int i = 0; i < 4000; ++i) {
            // The results do not matter here: some are refused.
            switch (random() % 12) {
            case 0: (void)s.setPosition(vec(kFar)); break;
            case 1: (void)s.setVelocity(vec(kFar)); break;
            case 2: (void)listener.setPosition(vec(kFar)); break;
            case 3: (void)listener.setVelocity(vec(kFar)); break;
            case 4: (void)listener.setOrientation(vec(kFar), vec(kFar)); break;
            case 5: (void)listener.setGain(number(most)); break;
            case 6: (void)s.setGain(number(most)); break;
            case 7: (void)s.setPitch(number(most)); break;
            case 8: (void)s.setReferenceDistance(number(most)); break;
            case 9: (void)s.setMaxDistance(number(most)); break;
            case 10: (void)s.setRolloffFactor(number(most)); break;
            case 11: (void)s.setRelative(random() % 2 == 0); break;
            }
            constexpr DistanceModel models[] = {DistanceModel::Off, DistanceModel::Inverse,
                DistanceModel::InverseClamped, DistanceModel::Linear, DistanceModel::LinearClamped,
                DistanceModel::Exponent, DistanceModel::ExponentClamped};
            if (i % 50 == 0)
                openal::orThrow(openal::Context(context).setDistanceModel(models[random() % 7]));
            openal::orThrow(s.play());
            openal::orThrow(d.render(out));
        }
    }
}

// ---- Limits, memory, threads ---------------------------------------------------------------------

void testSourceLimit()
{
    const RawDevice c(48000, 1, ALC_FLOAT_SOFT);
    std::vector<ALuint> ids;
    int error = AL_NO_ERROR;
    while (error == AL_NO_ERROR) {
        ALuint id = 0;
        error = raw([&] { alGenSources(1, &id); });
        ids.push_back(id);
    }
    const auto d = openal::orThrow(openal::LoopbackDevice<float>::open(48000, Channels::Mono));
    const auto context = openal::orThrow(openal::Context::create(d));
    std::vector<openal::Source> sources;
    for (std::size_t i = 0; i + 1 < ids.size(); ++i)
        sources.push_back(openal::orThrow(openal::Source::create(context)));
    assert(error == AL_OUT_OF_MEMORY && sources.size() == 256);
    assert(alCode(openal::Source::create(context)) == error);
    sources.pop_back();
    assert(alCode(openal::Source::create(context)) == AL_NO_ERROR);
}

// Out of memory is not "no such sound device". The first allocations are the wrapper's own, or C does without them.
void testOpenOutOfMemory()
{
#if !defined(_MSC_VER) || !defined(_DEBUG) // as below
    for (int n = 1;; ++n) {
        assert(n < 10);
        failCountdown = n;
        try {
            const auto r = openal::Device::open("No Output");
            failCountdown = 0;
            if (r)
                continue;
            assert(alcCode(r) == ALC_OUT_OF_MEMORY && r.error().message == "Out of Memory");
            return;
        } catch (const std::bad_alloc&) {
            failCountdown = 0;
        }
    }
#endif
}

// Difference 2: fails every allocation in turn. The wrapper either throws (its own) or says out_of_memory
// (C's); it never claims success, and everything stays usable.
void testOutOfMemory()
{
#if !defined(_MSC_VER) || !defined(_DEBUG) // the debug STL of MSVC allocates in noexcept constructors
    const auto d = openal::orThrow(openal::LoopbackDevice<float>::open(48000, Channels::Mono));
    const auto context = openal::orThrow(openal::Context::create(d));
    ALCcontext* const c = context.native();
    const std::vector<float> samples(1000, 0.5f);

    // C itself, as documented above.
    ALuint id = 0;
    alGenBuffersDirect(c, 1, &id);
    alGetErrorDirect(c);
    failCountdown = 1;
    alBufferDataDirect(c, id, AL_FORMAT_MONO_FLOAT32, samples.data(), 4000, 48000);
    assert(failCountdown.exchange(0) <= 0 && alGetErrorDirect(c) == AL_NO_ERROR);
    ALint size = -1;
    alGetBufferiDirect(c, id, AL_SIZE, &size);
    assert(size == 0);
    alDeleteBuffersDirect(c, 1, &id);

    // Fails allocation 1, 2, ... of call() until it succeeds, or the first `most`. Returns how many were failed.
    const auto failEach = [&](auto call, auto check, int most = INT_MAX) {
        for (int n = 1; n <= most; ++n) {
            failCountdown = n;
            int code = -1;
            try {
                const auto r = call();
                const bool failed = failCountdown.exchange(0) <= 0;
                code = alCode(r);
                if (code == AL_NO_ERROR) {
                    assert(!failed);
                    return n - 1;
                }
            } catch (const std::bad_alloc&) {
                failCountdown = 0;
                code = AL_OUT_OF_MEMORY;
            }
            assert(code == AL_OUT_OF_MEMORY);
            check();
        }
        return most;
    };

    const auto nothing = [] {};
    assert(failEach([&] { return openal::Buffer::create(context, samples, Channels::Mono, 48000); }, nothing) >= 2);
    const auto b = openal::orThrow(openal::Buffer::create(context, samples, Channels::Mono, 48000));
    assert(b.id() == 1); // the failed ones were deleted
    // Only the first 3: one or two are the wrapper's own, the others get C's first block of 64 sources. The next
    // one is in al::Source::Source(), noexcept with a std::deque inside: there OpenAL Soft ends the program itself.
    assert(failEach([&] { return openal::Source::create(context); }, nothing, 3) == 3);
    auto source = openal::orThrow(openal::Source::create(context));
    assert(source.id() == 1); // nothing was left behind by the failed ones

    int failures = 0;
    ALint queued = 0;
    const auto still300 = [&] {
        alGetSourceiDirect(c, source.id(), AL_BUFFERS_QUEUED, &queued);
        assert(queued == 300);
    };
    for (int i = 0; i < 300; ++i) {
        failures += failEach([&] { return source.queue(b); }, [&] {
            alGetSourceiDirect(c, source.id(), AL_BUFFERS_QUEUED, &queued);
            assert(queued == i);
        });
        openal::orThrow(source.state());
    }
    still300();
    assert(failures > 0);
    // The queue holds the same buffer, so AL_BUFFER alone would not tell that C has changed nothing.
    assert(failEach([&] { return source.setBuffer(b); }, still300) > 0);
    openal::orThrow(source.clearBuffers());
    for (int i = 0; i < 300; ++i)
        openal::orThrow(source.queue(b));
    assert(failEach([&] { return source.clearBuffers(); }, still300) > 0);
    openal::orThrow(source.queue(b)); // C has let go of the queue, so another setBuffer is not in the way
    openal::orThrow(source.stop());
    assert(openal::orThrow(source.unqueue()) == 0); // never played
#endif
}

// alGetError is per thread: the errors of one thread never show up in another, on the same context.
void testThreads()
{
    auto d = openal::orThrow(openal::LoopbackDevice<float>::open(48000, Channels::Stereo));
    const auto context = openal::orThrow(openal::Context::create(d));
    const auto b = openal::orThrow(openal::Buffer::create(context, tone<float>(500, 0.1f), Channels::Mono, 48000));
    std::atomic<int> running{4};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&, t] {
            for (int i = 0; i < 300; ++i) {
                auto s = openal::orThrow(openal::Source::create(context));
                if (t % 2)
                    openal::orThrow(s.queue(b));
                else
                    openal::orThrow(s.setBuffer(b));
                for (int k = 0; k < 5; ++k) {
                    assert(s.setGain(static_cast<float>(k)));
                    assert(s.setPitch(-1.0f).error().code == openal::errc::invalid_value);
                    assert(s.play());
                }
                if (i % 50 == 0) {
                    assert(openal::Device::names().size() == 1);
                    assert(openal::Device::open("no such device").error().code == openal::alc_errc::invalid_value);
                    assert(openal::LoopbackDevice<float>::open(48000, Channels::Mono));
                }
            }
            --running;
        });
    std::vector<float> out(512);
    while (running > 0)
        openal::orThrow(d.render(out));
    for (auto& t : threads)
        t.join();
}

// ALC keeps the error of a failed open and the list of names once per process, so these need the lock of the wrapper.
void testDeviceThreads()
{
    const auto names = openal::Device::names();
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
        threads.emplace_back([&] {
            for (int i = 0; i < 200; ++i)
                assert(openal::Device::open("no such device").error().code == openal::alc_errc::invalid_value);
            for (int i = 0; i < 2000; ++i) // without the lock this reads freed memory
                assert(openal::Device::names() == names);
        });
    for (auto& t : threads)
        t.join();
}

} // namespace

int main()
{
#ifdef _MSC_VER // a failed assert prints and exits instead of opening a dialog
    _set_error_mode(_OUT_TO_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
    // Never a real sound card, and no log of the errors made on purpose: read once, at the first call.
#ifdef _WIN32
    _putenv_s("ALSOFT_DRIVERS", "null");
    _putenv_s("ALSOFT_LOGLEVEL", "0");
#else
    setenv("ALSOFT_DRIVERS", "null", 1);
    setenv("ALSOFT_LOGLEVEL", "0", 1);
#endif
    alcGetError(nullptr);

    testErrors();
    testDevice();
    testLoopbackOpen<std::uint8_t>();
    testLoopbackOpen<std::int16_t>();
    testLoopbackOpen<float>();
    testHrtf();
    testStaleErrors();
    testBuffers<std::uint8_t>();
    testBuffers<std::int16_t>();
    testBuffers<float>();
    testRender<std::uint8_t>();
    testRender<std::int16_t>();
    testRender<float>();
    for (unsigned seed = 1; seed <= 4; ++seed) {
        testRandomCalls<float>(2, seed, 1500);
        testRandomCalls<std::int16_t>(1, seed + 10, 1500);
        testRandomCalls<std::uint8_t>(6, seed + 20, 1500);
    }
    testStreaming();
    testLifetime();
    testBufferInUse();
    testOtherDevice();
    testMovedFrom();
    testFarAway();
    testHugeNumbers();
    testSourceLimit();
    testOpenOutOfMemory();
    testOutOfMemory();
    testThreads();
    testDeviceThreads();
    std::printf("OK: %d results compared, %d of them errors\n", compared, errors);
}
