#pragma once
// C++17/C++23 RAII wrapper for OpenAL Soft 1.25.2: Device (or LoopbackDevice, which renders into memory),
// Context with its Listener, Buffer, Source. Errors carry the code of alGetError (openal::errc) or of
// alcGetError (openal::alc_errc) as std::error_code.
//
// No current context: every call names its context (ALC_EXT_direct_context), so alcMakeContextCurrent is
// never needed, never called, and the context another library has made current is left alone.
//
// Lifetime: a Device, Context, Buffer or Listener is a handle; copies share one OpenAL object. Each object
// keeps what it needs alive: a Source its Context and the Buffers it plays or queues, a Buffer the Context
// it was made with, a Context its Device. Destroy them in any order; the OpenAL object goes with its last user.
// But destroy all of them before main() ends or std::exit() is called, also those in global and static variables:
// with MinGW a program that still has a Context then often aborts (a thread of OpenAL still waits inside libstdc++).
//
// Threads: different objects may be used from different threads at the same time, also on one context (C keeps
// the error state per thread). One Source or one LoopbackDevice: from one thread at a time; Context::create on a
// LoopbackDevice counts as using it, so never during its render().

#ifndef AL_ALEXT_PROTOTYPES
#define AL_ALEXT_PROTOTYPES // declares the extension functions; CMake links the pinned release statically
#endif
#include <AL/al.h>
#include <AL/alc.h>
#include <AL/alext.h>

#include <array>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace openal {

// The codes, Error and the small types are shared by the C++17 and C++23 variants below: one category
// object each, so error codes compare equal in a program that mixes both standards.

// alGetError: Buffer, Source, Listener, distance model.
enum class errc {
    invalid_name = AL_INVALID_NAME,
    invalid_enum = AL_INVALID_ENUM,
    invalid_value = AL_INVALID_VALUE,
    invalid_operation = AL_INVALID_OPERATION,
    out_of_memory = AL_OUT_OF_MEMORY,
};

// alcGetError: Device, Context. The same numbers as errc with other meanings (0xA001 is invalid_name there and
// invalid_device here); the categories differ, so an errc never equals an alc_errc.
enum class alc_errc {
    invalid_device = ALC_INVALID_DEVICE,
    invalid_context = ALC_INVALID_CONTEXT,
    invalid_enum = ALC_INVALID_ENUM,
    invalid_value = ALC_INVALID_VALUE,
    out_of_memory = ALC_OUT_OF_MEMORY,
};

} // namespace openal

template <>
struct std::is_error_code_enum<openal::errc> : std::true_type {};
template <>
struct std::is_error_code_enum<openal::alc_errc> : std::true_type {};

namespace openal {

// name() "openal"; message() is alGetString's text, which C gives only with a context at hand.
inline const std::error_category& category() noexcept
{
    struct Category : std::error_category {
        const char* name() const noexcept override { return "openal"; }
        std::string message(int c) const override
        {
            switch (c) {
            case AL_NO_ERROR: return "No Error";
            case AL_INVALID_NAME: return "Invalid Name";
            case AL_INVALID_ENUM: return "Invalid Enum";
            case AL_INVALID_VALUE: return "Invalid Value";
            case AL_INVALID_OPERATION: return "Invalid Operation";
            case AL_OUT_OF_MEMORY: return "Out of Memory";
            default: return "Unknown OpenAL error " + std::to_string(c);
            }
        }
    };
    static const Category c;
    return c;
}

// name() "openal-alc"; message() is alcGetString's text (a table: for an unknown code C would set an error).
inline const std::error_category& alc_category() noexcept
{
    struct Category : std::error_category {
        const char* name() const noexcept override { return "openal-alc"; }
        std::string message(int c) const override
        {
            switch (c) {
            case ALC_NO_ERROR: return "No Error";
            case ALC_INVALID_DEVICE: return "Invalid Device";
            case ALC_INVALID_CONTEXT: return "Invalid Context";
            case ALC_INVALID_ENUM: return "Invalid Enum";
            case ALC_INVALID_VALUE: return "Invalid Value";
            case ALC_OUT_OF_MEMORY: return "Out of Memory";
            default: return "Unknown OpenAL ALC error " + std::to_string(c);
            }
        }
    };
    static const Category c;
    return c;
}

inline std::error_code make_error_code(errc e) noexcept { return {static_cast<int>(e), category()}; }
inline std::error_code make_error_code(alc_errc e) noexcept { return {static_cast<int>(e), alc_category()}; }

struct Error {
    std::error_code code; // compare: e.code == openal::errc::invalid_value, e.code == openal::alc_errc::invalid_value
    std::string message;  // code.message(), or a clearer text for the errors the wrapper itself finds
};

struct Vec3 {
    float x = 0, y = 0, z = 0;
};

// The value is the number of channels. Only Mono sounds are placed in 3D; the others play as they are.
enum class Channels { Mono = 1, Stereo = 2, Quad = 4, Surround51 = 6, Surround61 = 7, Surround71 = 8 };

// Binaural sound for headphones, stereo output only. Auto: OpenAL Soft decides (on when it detects headphones).
enum class Hrtf { Off = ALC_FALSE, On = ALC_TRUE, Auto = ALC_DONT_CARE_SOFT };

enum class State { Initial = AL_INITIAL, Playing = AL_PLAYING, Paused = AL_PAUSED, Stopped = AL_STOPPED };

// How gain falls with distance. The Clamped ones never go above the gain at the reference distance.
enum class DistanceModel {
    Off = AL_NONE, // no fall at all; not called None, which is a macro in <X11/X.h>
    Inverse = AL_INVERSE_DISTANCE,
    InverseClamped = AL_INVERSE_DISTANCE_CLAMPED, // the default of OpenAL
    Linear = AL_LINEAR_DISTANCE,                  // Linear needs Source::setMaxDistance to have any effect
    LinearClamped = AL_LINEAR_DISTANCE_CLAMPED,
    Exponent = AL_EXPONENT_DISTANCE,
    ExponentClamped = AL_EXPONENT_DISTANCE_CLAMPED,
};

namespace shared {
// Guards the parts of ALC that are one per process: the error of a failed open and the device name list.
inline std::mutex alcMutex;
} // namespace shared

} // namespace openal

// C++23: std::expected and std::span. Older: the header-only tl::expected and span-lite (which
// itself uses std::span in C++20), fetched by CMake and installed next to this header.
// Each variant opens its own inline namespace, so a program mixing C++17 and C++23 targets gets
// distinct symbols instead of one inline function name with two different return types.
#if __has_include(<version>)
#include <version>
#endif
#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
#include <expected>
#include <span>
namespace openal { inline namespace cxx23 {
using std::expected;
using std::span;
using std::unexpected;
#else
#include <nonstd/span.hpp>
#include <tl/expected.hpp>
namespace openal { inline namespace cxx17 {
using nonstd::span;
using tl::expected;
using tl::unexpected;
#endif

template <class T>
using Result = expected<T, Error>;

// The exception API for every function: throws std::system_error(code, message).
template <class T>
T orThrow(Result<T> r)
{
    if (!r) {
        const Error& e = r.error();
        if (e.message == e.code.message())
            throw std::system_error(e.code); // what() would repeat the same text twice
        throw std::system_error(e.code, e.message);
    }
    if constexpr (!std::is_void_v<T>)
        return std::move(*r);
}

namespace detail {

inline unexpected<Error> fail(std::error_code code, const char* message = nullptr)
{
    return unexpected<Error>(Error{code, message ? std::string(message) : code.message()});
}

// Call with the error state cleared right before the failed ALC call. device NULL: the process-wide error.
// message: what invalid_value means here; it would be wrong for the other codes, such as out_of_memory.
inline unexpected<Error> alcFail(ALCdevice* device, const char* message = nullptr)
{
    if (const ALCenum e = alcGetError(device); e != ALC_NO_ERROR)
        return fail(static_cast<alc_errc>(e), e == ALC_INVALID_VALUE ? message : nullptr);
    // C only logs some internal failures and sets no code; never return a "success" error.
    return fail(std::make_error_code(std::errc::state_not_recoverable));
}

// One AL call and its error. alGetError keeps the first error until it is read, so an older one (from the
// user's own C calls or from a destructor) is dropped first.
template <class F, class... Args>
Result<void> call(ALCcontext* context, F f, Args... args)
{
    alGetErrorDirect(context);
    f(context, args...);
    if (const ALenum e = alGetErrorDirect(context); e != AL_NO_ERROR)
        return fail(static_cast<errc>(e));
    return {};
}

// Far bigger than any scene. C squares these numbers, and from about 1.8e19 on that is infinity: the sound then has no
// direction and is up to 500 times too loud. Near the largest float C even hangs, or reads out of bounds with HRTF.
inline bool tooBig(Vec3 v) noexcept
{
    constexpr float most = 1e18f; // also leaves room for the difference of two positions
    return std::fabs(v.x) > most || std::fabs(v.y) > most || std::fabs(v.z) > most;
}

struct DeviceState {
    ALCdevice* handle = nullptr;
    std::array<ALCint, 9> attributes{}; // for every alcCreateContext on the device; key, value, ..., 0
    DeviceState() = default;
    DeviceState(const DeviceState&) = delete;
    DeviceState& operator=(const DeviceState&) = delete;
    ~DeviceState()
    {
        if (handle)
            alcCloseDevice(handle);
    }
};

struct ContextState {
    std::shared_ptr<DeviceState> device;
    ALCcontext* handle = nullptr;
    explicit ContextState(std::shared_ptr<DeviceState> d) noexcept : device(std::move(d)) {}
    ContextState(const ContextState&) = delete;
    ContextState& operator=(const ContextState&) = delete;
    ~ContextState()
    {
        if (handle)
            alcDestroyContext(handle);
    }
};

struct BufferState {
    std::shared_ptr<ContextState> context;
    ALuint id = 0;
    explicit BufferState(std::shared_ptr<ContextState> c) noexcept : context(std::move(c)) {}
    BufferState(const BufferState&) = delete;
    BufferState& operator=(const BufferState&) = delete;
    ~BufferState() { alDeleteBuffersDirect(context->handle, 1, &id); } // C ignores id 0
};

struct SourceState {
    std::shared_ptr<ContextState> context;
    std::list<std::shared_ptr<BufferState>> buffers; // the ones C holds, in queue order: C refuses to delete them
    ALuint id = 0;
    explicit SourceState(std::shared_ptr<ContextState> c) : context(std::move(c)) {} // an empty list may allocate
    SourceState(const SourceState&) = delete;
    SourceState& operator=(const SourceState&) = delete;
    ~SourceState()
    {
        if (id != 0)
            alDeleteSourcesDirect(context->handle, 1, &id); // stops it; before its buffers go
    }
};

template <class Sample>
inline constexpr bool isSample =
    std::is_same_v<Sample, std::uint8_t> || std::is_same_v<Sample, std::int16_t> || std::is_same_v<Sample, float>;

template <class Sample>
constexpr ALenum bySample(ALenum u8, ALenum i16, ALenum f32) noexcept
{
    static_assert(isSample<Sample>, "samples are std::uint8_t (silence is 128), std::int16_t or float (-1..1)");
    return std::is_same_v<Sample, std::uint8_t> ? u8 : std::is_same_v<Sample, std::int16_t> ? i16 : f32;
}

// 0 for a value cast from a wrong number: C answers invalid_enum (or invalid_value for a device).
template <class Sample>
constexpr ALenum bufferFormat(Channels c) noexcept
{
    switch (c) {
    case Channels::Mono: return bySample<Sample>(AL_FORMAT_MONO8, AL_FORMAT_MONO16, AL_FORMAT_MONO_FLOAT32);
    case Channels::Stereo: return bySample<Sample>(AL_FORMAT_STEREO8, AL_FORMAT_STEREO16, AL_FORMAT_STEREO_FLOAT32);
    case Channels::Quad: return bySample<Sample>(AL_FORMAT_QUAD8, AL_FORMAT_QUAD16, AL_FORMAT_QUAD32);
    case Channels::Surround51: return bySample<Sample>(AL_FORMAT_51CHN8, AL_FORMAT_51CHN16, AL_FORMAT_51CHN32);
    case Channels::Surround61: return bySample<Sample>(AL_FORMAT_61CHN8, AL_FORMAT_61CHN16, AL_FORMAT_61CHN32);
    case Channels::Surround71: return bySample<Sample>(AL_FORMAT_71CHN8, AL_FORMAT_71CHN16, AL_FORMAT_71CHN32);
    }
    return 0;
}

constexpr ALCenum deviceLayout(Channels c) noexcept
{
    switch (c) {
    case Channels::Mono: return ALC_MONO_SOFT;
    case Channels::Stereo: return ALC_STEREO_SOFT;
    case Channels::Quad: return ALC_QUAD_SOFT;
    case Channels::Surround51: return ALC_5POINT1_SOFT;
    case Channels::Surround61: return ALC_6POINT1_SOFT;
    case Channels::Surround71: return ALC_7POINT1_SOFT;
    }
    return 0;
}

} // namespace detail

// A sound card (or another output of the system).
class Device {
public:
    // Empty name: the default device. Errors: invalid_value (no such device, or no usable sound system at all),
    // out_of_memory. Without a sound system C silently opens a device called "No Output"; here that is an error,
    // unless you ask for it by that name.
    static Result<Device> open(std::string_view name = {}, Hrtf hrtf = Hrtf::Auto)
    {
        constexpr const char* noDevice =
            "no such sound device, or OpenAL Soft found no usable sound system (ALSOFT_LOGLEVEL=3 shows why)";
        if (name.find('\0') != std::string_view::npos)
            return detail::fail(alc_errc::invalid_value, "the device name contains a NUL");
        const std::string cName(name);
        auto state = std::make_shared<detail::DeviceState>();
        // Auto sends no attributes: with any, each new context would restart the output of the others.
        if (hrtf != Hrtf::Auto)
            state->attributes = {ALC_HRTF_SOFT, static_cast<ALCint>(hrtf)};
        {
            const std::lock_guard lock(shared::alcMutex);
            alcGetError(nullptr);
            state->handle = alcOpenDevice(name.empty() ? nullptr : cName.c_str());
            if (!state->handle)
                return detail::alcFail(nullptr, noDevice);
        }
        Device device(std::move(state));
        const auto silent = [](std::string_view s) { // on Windows C puts "OpenAL Soft on " before every name
            constexpr std::string_view null = "No Output";
            return s.size() >= null.size() && s.substr(s.size() - null.size()) == null;
        };
        if (silent(device.name()) && !silent(name))
            return detail::fail(alc_errc::invalid_value, noDevice);
        return device;
    }

    // The names open() takes, the default device first. Without a sound system: only "No Output", or none.
    static std::vector<std::string> names()
    {
        std::vector<std::string> all;
        const std::lock_guard lock(shared::alcMutex); // the next call frees the list
        const ALCchar* p = alcGetString(nullptr, ALC_ALL_DEVICES_SPECIFIER); // "first\0second\0\0"
        while (p && *p) {
            all.emplace_back(p);
            p += all.back().size() + 1;
        }
        return all;
    }

    // The device that was opened; "OpenAL Soft" for a LoopbackDevice, empty when moved from.
    std::string name() const
    {
        const ALCchar* s = state_ ? alcGetString(state_->handle, ALC_ALL_DEVICES_SPECIFIER) : nullptr;
        return s ? s : "";
    }

    // Is HRTF really on? Known once the device has a context (for a LoopbackDevice at once).
    bool hrtf() const
    {
        ALCint on = ALC_FALSE;
        if (state_)
            alcGetIntegerv(state_->handle, ALC_HRTF_SOFT, 1, &on);
        return on == ALC_TRUE;
    }

    // For the parts of OpenAL this wrapper leaves out; NULL when moved from. Do not close it.
    ALCdevice* native() const noexcept { return state_ ? state_->handle : nullptr; }

protected:
    explicit Device(std::shared_ptr<detail::DeviceState> s) noexcept : state_(std::move(s)) {}
    std::shared_ptr<detail::DeviceState> state_;
    friend class Context;
};

// Renders into memory instead of a sound card (ALC_SOFT_loopback): time moves only in render().
// Sample: std::uint8_t (silence is 128), std::int16_t or float.
template <class Sample>
class LoopbackDevice : public Device {
public:
    // rate: 8000..192000 Hz. Errors: invalid_value (rate or layout), out_of_memory.
    static Result<LoopbackDevice> open(int rate, Channels layout, Hrtf hrtf = Hrtf::Auto)
    {
        auto state = std::make_shared<detail::DeviceState>();
        state->attributes = {
            ALC_FORMAT_CHANNELS_SOFT, detail::deviceLayout(layout),
            ALC_FORMAT_TYPE_SOFT,     detail::bySample<Sample>(ALC_UNSIGNED_BYTE_SOFT, ALC_SHORT_SOFT, ALC_FLOAT_SOFT),
            ALC_FREQUENCY,            rate,
            ALC_HRTF_SOFT,            static_cast<ALCint>(hrtf)};
        {
            const std::lock_guard lock(shared::alcMutex);
            alcGetError(nullptr);
            state->handle = alcLoopbackOpenDeviceSOFT(nullptr);
            if (!state->handle)
                return detail::alcFail(nullptr);
        }
        // Until the first context exists C renders stereo float whatever the caller wants, so past the end of a
        // buffer meant for a smaller format. Set the format now.
        if (!alcResetDeviceSOFT(state->handle, state->attributes.data()))
            return detail::alcFail(state->handle, "bad sample rate or channel layout");
        return LoopbackDevice(std::move(state), static_cast<std::size_t>(layout));
    }

    // Renders the next out.size() / channels frames, interleaved. Allocates and locks nothing itself.
    // Errors: invalid_value (not whole frames, or over INT_MAX of them), invalid_device (moved from).
    Result<void> render(span<Sample> out)
    {
        if (!rendered_)
            return detail::fail(alc_errc::invalid_device, "the device was moved from");
        const std::size_t frames = out.size() / channels_;
        if (out.size() % channels_ != 0 || frames > INT_MAX)
            return detail::fail(alc_errc::invalid_value, "the output is not whole frames, or too long");
        if (frames != 0) // C cannot fail here: the device and the arguments are good
            alcRenderSamplesSOFT(rendered_->handle, out.data(), static_cast<ALCsizei>(frames));
        return {};
    }

private:
    LoopbackDevice(std::shared_ptr<detail::DeviceState> s, std::size_t channels) noexcept
        : Device(s), rendered_(std::move(s)), channels_(channels)
    {
    }
    // Same as state_, which an assignment through a Device& could change to a device with another format.
    std::shared_ptr<detail::DeviceState> rendered_;
    std::size_t channels_;
};

// Where the sounds are heard from: one per context, got from Context::listener().
// Every setter: invalid_value for NaN, infinity, a negative gain, or a number over 1e18 in a Vec3; the old value
// then stays.
class Listener {
public:
    Result<void> setPosition(Vec3 p) { return set(AL_POSITION, p); }
    Result<void> setVelocity(Vec3 v) { return set(AL_VELOCITY, v); } // Doppler only
    Result<void> setGain(float gain) { return call(alListenerfDirect, AL_GAIN, gain); }

    // at: where the listener looks, up: where the top of the head points. Default: {0, 0, -1}, {0, 1, 0}.
    Result<void> setOrientation(Vec3 at, Vec3 up)
    {
        if (detail::tooBig(at) || detail::tooBig(up))
            return detail::fail(errc::invalid_value);
        const float v[] = {at.x, at.y, at.z, up.x, up.y, up.z};
        return call(alListenerfvDirect, AL_ORIENTATION, static_cast<const ALfloat*>(v));
    }

private:
    explicit Listener(std::shared_ptr<detail::ContextState> c) noexcept : context_(std::move(c)) {}
    template <class F, class... Args>
    Result<void> call(F f, Args... args)
    {
        if (!context_)
            return detail::fail(alc_errc::invalid_context, "the context was moved from");
        return detail::call(context_->handle, f, args...);
    }
    Result<void> set(ALenum what, Vec3 v)
    {
        if (detail::tooBig(v))
            return detail::fail(errc::invalid_value);
        return call(alListener3fDirect, what, v.x, v.y, v.z);
    }
    std::shared_ptr<detail::ContextState> context_;
    friend class Context;
};

// A scene on a device: its sources and one listener. Never made current.
class Context {
public:
    // Errors: invalid_device (moved from, or the sound card is gone), invalid_value, out_of_memory.
    static Result<Context> create(const Device& device)
    {
        if (!device.state_)
            return detail::fail(alc_errc::invalid_device, "the device was moved from");
        auto state = std::make_shared<detail::ContextState>(device.state_);
        ALCdevice* const d = device.state_->handle;
        const std::lock_guard lock(shared::alcMutex);
        alcGetError(d);
        state->handle = alcCreateContext(d, device.state_->attributes.data());
        if (!state->handle)
            return detail::alcFail(d);
        return Context(std::move(state));
    }

    Listener listener() const { return Listener(state_); }

    Result<void> setDistanceModel(DistanceModel m) { return listener().call(alDistanceModelDirect, static_cast<ALenum>(m)); }

    // For the parts of OpenAL this wrapper leaves out (alGen...Direct(native(), ...)); NULL when moved from.
    ALCcontext* native() const noexcept { return state_ ? state_->handle : nullptr; }

private:
    explicit Context(std::shared_ptr<detail::ContextState> s) noexcept : state_(std::move(s)) {}
    std::shared_ptr<detail::ContextState> state_;
    friend class Buffer;
    friend class Source;
};

// Samples copied into OpenAL; they never change. Works in every context of its device.
class Buffer {
public:
    // samples: interleaved; std::uint8_t (silence is 128), std::int16_t or float. rate: above 0 Hz, any.
    // Errors: invalid_value (not whole frames, over INT_MAX bytes, rate below 1), invalid_enum (channels cast
    // from a wrong number), out_of_memory, alc_errc::invalid_context (moved from).
    static Result<Buffer> create(const Context& c, span<const std::uint8_t> samples, Channels channels, int rate)
    {
        return make(c, samples, channels, rate);
    }
    static Result<Buffer> create(const Context& c, span<const std::int16_t> samples, Channels channels, int rate)
    {
        return make(c, samples, channels, rate);
    }
    static Result<Buffer> create(const Context& c, span<const float> samples, Channels channels, int rate)
    {
        return make(c, samples, channels, rate);
    }

    // For the parts of OpenAL this wrapper leaves out; 0 when moved from. Do not delete it.
    ALuint id() const noexcept { return state_ ? state_->id : 0; }

private:
    explicit Buffer(std::shared_ptr<detail::BufferState> s) noexcept : state_(std::move(s)) {}

    template <class Sample>
    static Result<Buffer> make(const Context& c, span<const Sample> samples, Channels channels, int rate)
    {
        if (!c.state_)
            return detail::fail(alc_errc::invalid_context, "the context was moved from");
        if (samples.size() > INT_MAX / sizeof(Sample))
            return detail::fail(errc::invalid_value, "a buffer holds at most INT_MAX bytes: use several and Source::queue");
        const auto bytes = static_cast<ALsizei>(samples.size() * sizeof(Sample));
        auto state = std::make_shared<detail::BufferState>(c.state_);
        ALCcontext* const context = c.state_->handle;
        auto r = detail::call(context, alGenBuffersDirect, 1, &state->id);
        if (r)
            r = detail::call(context, alBufferDataDirect, state->id, detail::bufferFormat<Sample>(channels),
                             static_cast<const ALvoid*>(samples.data()), bytes, rate);
        ALint stored = 0;
        if (r)
            r = detail::call(context, alGetBufferiDirect, state->id, AL_SIZE, &stored);
        if (!r)
            return unexpected<Error>(r.error());
        if (stored != bytes) // without memory for the samples C logs it, sets no error and leaves the buffer empty
            return detail::fail(errc::out_of_memory);
        return Buffer(std::move(state));
    }

    std::shared_ptr<detail::BufferState> state_;
    friend class Source;
};

// Plays either one sound (setBuffer) or a stream (queue + unqueue). Move-only; the destructor stops it.
// Every call on a source that was moved from: invalid_name.
class Source {
public:
    // Errors: out_of_memory (also over 256 sources in one context), alc_errc::invalid_context (moved from).
    static Result<Source> create(const Context& c)
    {
        if (!c.state_)
            return detail::fail(alc_errc::invalid_context, "the context was moved from");
        auto state = std::make_unique<detail::SourceState>(c.state_);
        if (auto r = detail::call(c.state_->handle, alGenSourcesDirect, 1, &state->id); !r)
            return unexpected<Error>(r.error());
        return Source(std::move(state));
    }

    // Playing: starts again from the beginning. Paused: goes on. Nothing to play: goes to Stopped, no error.
    Result<void> play() { return call(alSourcePlayDirect); }
    Result<void> pause() { return call(alSourcePauseDirect); } // only a playing source; otherwise no effect
    Result<void> stop() { return call(alSourceStopDirect); }   // the next play() starts from the beginning

    Result<State> state() const
    {
        const auto s = get(AL_SOURCE_STATE);
        if (!s)
            return unexpected<Error>(s.error());
        return static_cast<State>(*s);
    }

    // Setters: invalid_value for NaN, infinity, a negative number where it makes no sense, or a position or velocity
    // over 1e18; the old value stays.
    Result<void> setLooping(bool on) { return call(alSourceiDirect, AL_LOOPING, on ? AL_TRUE : AL_FALSE); }
    Result<void> setGain(float gain) { return call(alSourcefDirect, AL_GAIN, gain); }    // 1: unchanged; over 1 capped
    Result<void> setPitch(float pitch) { return call(alSourcefDirect, AL_PITCH, pitch); } // 2: an octave up, twice as fast
    Result<void> setPosition(Vec3 p) { return set(AL_POSITION, p); }
    Result<void> setVelocity(Vec3 v) { return set(AL_VELOCITY, v); } // Doppler only
    // true: the position is relative to the listener, {0, 0, 0} is inside the head.
    Result<void> setRelative(bool on) { return call(alSourceiDirect, AL_SOURCE_RELATIVE, on ? AL_TRUE : AL_FALSE); }
    // For the distance model: full gain up to `reference` (1), no further fall past `max`, `rolloff` 1 is normal.
    Result<void> setReferenceDistance(float d) { return call(alSourcefDirect, AL_REFERENCE_DISTANCE, d); }
    Result<void> setMaxDistance(float d) { return call(alSourcefDirect, AL_MAX_DISTANCE, d); }
    Result<void> setRolloffFactor(float f) { return call(alSourcefDirect, AL_ROLLOFF_FACTOR, f); }

    // One sound. Replaces what was set or queued before. Errors: invalid_operation (playing or paused),
    // invalid_name (moved from, or a buffer of another device).
    Result<void> setBuffer(const Buffer& b)
    {
        auto r = usable(b);
        if (!r)
            return r;
        std::list<std::shared_ptr<detail::BufferState>> next{b.state_}; // may throw: before C is changed
        r = call(alSourceiDirect, AL_BUFFER, static_cast<ALint>(b.id()));
        // C sets no error when it runs out of memory here, and keeps the old queue (maybe with this very buffer).
        if (r && (get(AL_SOURCE_TYPE) != AL_STATIC || get(AL_BUFFER) != static_cast<ALint>(b.id())))
            r = detail::fail(errc::out_of_memory);
        if (r)
            state_->buffers.swap(next); // the old ones are released only now that C has let go of them
        return r;
    }

    // Lets go of the sound or of the whole queue; needed between setBuffer and queue.
    // Errors: invalid_operation (playing or paused), out_of_memory.
    Result<void> clearBuffers()
    {
        auto r = call(alSourceiDirect, AL_BUFFER, 0);
        if (r && get(AL_BUFFERS_QUEUED) != 0) // as in setBuffer
            r = detail::fail(errc::out_of_memory);
        if (r)
            state_->buffers.clear();
        return r;
    }

    // Streaming: adds a buffer at the end. All in one queue need the same sample type, channels and rate.
    // Errors: invalid_operation (another format, or setBuffer was used: clearBuffers() first), invalid_name (as above).
    Result<void> queue(const Buffer& b)
    {
        auto r = usable(b);
        if (!r)
            return r;
        std::list<std::shared_ptr<detail::BufferState>> next{b.state_}; // may throw: before C is changed
        const ALuint id = b.id();
        r = call(alSourceQueueBuffersDirect, 1, &id);
        if (r && get(AL_BUFFERS_QUEUED) != static_cast<ALint>(state_->buffers.size() + 1)) // as in setBuffer
            r = detail::fail(errc::out_of_memory);
        if (r)
            state_->buffers.splice(state_->buffers.end(), next);
        return r;
    }

    // Streaming: takes the buffers that were played off the front of the queue and returns how many.
    // 0 for a looping source. Stopped: all of them, also those queued after it stopped. And play() starts from the
    // front, so when a stream has run dry: clearBuffers(), then queue() and play(), or the old sound comes again.
    Result<int> unqueue()
    {
        const auto played = get(AL_BUFFERS_PROCESSED);
        for (int i = 0; played && i < *played; ++i) {
            ALuint id = 0;
            if (const auto r = call(alSourceUnqueueBuffersDirect, 1, &id); !r)
                return unexpected<Error>(r.error());
            state_->buffers.pop_front();
        }
        return played;
    }

    // For the parts of OpenAL this wrapper leaves out; 0 when moved from. Do not delete it, nor change its buffers.
    ALuint id() const noexcept { return state_ ? state_->id : 0; }

private:
    explicit Source(std::unique_ptr<detail::SourceState> s) noexcept : state_(std::move(s)) {}

    template <class F, class... Args>
    Result<void> call(F f, Args... args) const
    {
        if (!state_)
            return detail::fail(errc::invalid_name, "the source was moved from");
        return detail::call(state_->context->handle, f, state_->id, args...);
    }

    Result<void> set(ALenum what, Vec3 v)
    {
        if (detail::tooBig(v))
            return detail::fail(errc::invalid_value);
        return call(alSource3fDirect, what, v.x, v.y, v.z);
    }

    Result<int> get(ALenum what) const
    {
        ALint value = 0;
        if (const auto r = call(alGetSourceiDirect, what, &value); !r)
            return unexpected<Error>(r.error());
        return value;
    }

    // Ids are per device: on another one the same number may be somebody else's buffer.
    Result<void> usable(const Buffer& b) const
    {
        if (!state_ || !b.state_)
            return detail::fail(errc::invalid_name, "the source or the buffer was moved from");
        if (b.state_->context->device != state_->context->device)
            return detail::fail(errc::invalid_name, "the buffer belongs to another device");
        return {};
    }

    std::unique_ptr<detail::SourceState> state_;
};

}} // namespace openal::cxx23 or openal::cxx17
