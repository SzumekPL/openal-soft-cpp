<p align="center">
  <img width="700" src="docs/logo.svg" alt="openal-soft-cpp: 3d sound for modern C++">
</p>

<p align="center">
  <img src="https://img.shields.io/badge/C%2B%2B-17%20%7C%2023-0ea5e9?style=flat-square" alt="C++17 and C++23">
  <img src="https://img.shields.io/badge/OpenAL%20Soft-1.25.2-e879f9?style=flat-square" alt="OpenAL Soft 1.25.2">
  <img src="https://img.shields.io/badge/wrapper-one%20header-0ea5e9?style=flat-square" alt="the wrapper is one header">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-3fb950?style=flat-square" alt="MIT license"></a>
</p>

<p align="center">
  <a href="#-quick-start">Quick start</a> ·
  <a href="#-api">API</a> ·
  <a href="#-errors">Errors</a> ·
  <a href="#-differences-from-the-c-api">Differences from C</a>
</p>

<h1></h1>

<img align="right" width="50%" src="docs/typed.svg" alt="The same job: 27 lines in C, 11 with openal-soft-cpp">

**The OpenAL Soft you know, without the pain of C.**

A small C++17/C++23 wrapper for [OpenAL Soft](https://openal-soft.org/) 1.25.2, the library for 3D sound: sources of sound and a listener have positions, and the library mixes what you hear from them.

- **Easy:** samples in a `std::vector`, positions as `{x, y, z}`.
- **Safe:** devices, contexts, buffers and sources free themselves, in any order.
- **Clear:** errors are values (`std::expected`), or exceptions with `openal::orThrow`.
- **Small:** one header, C++17 or C++23.
- **Tested:** about 40 thousand comparisons with the C API, also of the mixed samples.

<br clear="right">

## 🚀 Quick start

### Step 1. Add it to your project

<details>
<summary><b>As a subfolder</b></summary>
<br>

```cmake
add_subdirectory(openal-soft-cpp)
target_link_libraries(my_app PRIVATE openal-soft_cpp::openal-soft_cpp)
```

</details>

<details>
<summary><b>As an installed package</b></summary>
<br>

First `cmake --install build --prefix <folder>`, then:

```cmake
find_package(openal-soft_cpp CONFIG REQUIRED) # with -DCMAKE_PREFIX_PATH=<folder>
target_link_libraries(my_app PRIVATE openal-soft_cpp::openal-soft_cpp)
```

The install puts the headers `AL/*.h`, the library and the two C++17 headers in `openal-soft_cpp` subfolders, so it does not overwrite the files of a system OpenAL.

</details>

### Step 2. Use it

```cpp
#include <openal.hpp>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>

int main()
{
    auto device = openal::Device::open(); // the default sound card
    if (!device) {
        std::fprintf(stderr, "open: %s\n", device.error().message.c_str());
        return 1;
    }
    // From here with exceptions: orThrow throws std::system_error.
    auto context = openal::orThrow(openal::Context::create(*device));

    std::vector<float> samples(48000); // a second of a 440 Hz tone
    for (std::size_t i = 0; i < samples.size(); ++i)
        samples[i] = 0.3f * std::sin(static_cast<float>(i) * 440 * 6.2832f / 48000);
    auto sound = openal::orThrow(openal::Buffer::create(context, samples, openal::Channels::Mono, 48000));

    auto source = openal::orThrow(openal::Source::create(context));
    openal::orThrow(source.setBuffer(sound));
    openal::orThrow(source.setPosition({2, 0, -1})); // on the right, a little to the front
    openal::orThrow(source.play());
    while (openal::orThrow(source.state()) == openal::State::Playing)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
}
```

In parts, when the sound is not all in memory (`nextChunk` is your function, an empty result means the end):

```cpp
int queued = 0;
for (std::vector<std::int16_t> chunk; !(chunk = nextChunk()).empty();) { // e.g. 100 ms each
    while ((queued -= openal::orThrow(source.unqueue())) == 4) // four are waiting: let one of them end
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const auto buffer = openal::orThrow(openal::Buffer::create(context, chunk, openal::Channels::Stereo, 44100));
    openal::orThrow(source.queue(buffer));
    ++queued;
    // The start, or nextChunk() took too long and the sound stopped: only this part of the queue has not played yet.
    if (openal::orThrow(source.state()) != openal::State::Playing) {
        openal::orThrow(source.clearBuffers());
        openal::orThrow(source.queue(buffer));
        queued = 1;
        openal::orThrow(source.play());
    }
}
while (openal::orThrow(source.state()) == openal::State::Playing) // the rest of the queue
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
```

To memory, without a sound card (tests, writing to a file, your own audio output):

```cpp
auto device = openal::orThrow(openal::LoopbackDevice<float>::open(48000, openal::Channels::Stereo));
auto context = openal::orThrow(openal::Context::create(device));
// ... sources as above ...
std::vector<float> out(2 * 480); // 480 stereo frames, so 10 ms
openal::orThrow(device.render(out));
```

## 📖 API

| Call | What it does |
|---|---|
| `openal::Device::open(name = {}, hrtf = Hrtf::Auto)` | Opens a sound card (`alcOpenDevice`): the default one or by name (UTF-8). |
| `openal::Device::names()` | The names of devices for `open`, the default one is first. |
| `Device::name()`, `hrtf()` | The name of the opened device; does HRTF really work (known after a context is created). |
| `openal::LoopbackDevice<Sample>::open(rate, channels, hrtf = Hrtf::Auto)` | A device that mixes to memory (`ALC_SOFT_loopback`). `Sample` is `std::uint8_t`, `std::int16_t` or `float`, `rate` from 8000 to 192000. It is also a `Device`, so it fits everywhere where a `Device` does. |
| `LoopbackDevice::render(out)` | Writes the next `out.size() / channels` frames to `out`. Time goes on only here. |
| `openal::Context::create(device)` | A scene on a device: its sources and one listener. |
| `Context::listener()` | The listener: `setPosition`, `setVelocity`, `setOrientation(at, up)`, `setGain`. |
| `Context::setDistanceModel(model)` | How the volume falls with the distance: `DistanceModel::InverseClamped` (default), `Linear`, `Exponent` and the others from C. |
| `openal::Buffer::create(context, samples, channels, rate)` | Copies samples (`std::uint8_t`, `std::int16_t` or `float`, channels in turns) to OpenAL. |
| `openal::Source::create(context)` | A source of sound. |
| `Source::setBuffer(buffer)`, `clearBuffers()` | One sound to play; taking off it or the whole queue. |
| `Source::queue(buffer)`, `unqueue()` | A stream: adds a buffer to the end of the queue; takes off those that were played and returns their number. |
| `Source::play()`, `pause()`, `stop()`, `state()` | Playing. `state()` is `State::Initial`, `Playing`, `Paused` or `Stopped`. |
| `Source::setLooping`, `setGain`, `setPitch`, `setPosition`, `setVelocity`, `setRelative` | Properties of a source. |
| `Source::setReferenceDistance`, `setMaxDistance`, `setRolloffFactor` | Parameters of the distance model for a source. |
| `Device::native()`, `Context::native()`, `Buffer::id()`, `Source::id()` | C handles for what the wrapper does not have. |
| `openal::Channels` | `Mono`, `Stereo`, `Quad`, `Surround51`, `Surround61`, `Surround71`; the value is the number of channels, so `static_cast<Channels>(n)` works, and a wrong number is an error. |
| `openal::Result<T>` | `openal::expected<T, openal::Error>` |
| `openal::expected`, `openal::span` | `std::expected` and `std::span` when the standard library has them (C++23, C++20); in C++17 `tl::expected` and `nonstd::span` (span-lite) with almost the same interface. |
| `openal::orThrow(result)` | Returns the value or throws `std::system_error` with the same code. |

<details>
<summary><b>Good to know: contexts, lifetime, positions, threads</b></summary>
<br>

- **There is no current context.** In C almost every function works on the context set by `alcMakeContextCurrent`, shared by the whole process, and this is where mistakes are easiest. The wrapper uses the extension `ALC_EXT_direct_context`, so each object knows its own context. It does not read or change the current context, also when another library set it.
- **The order of destroying does not matter.** Each object keeps alive what it needs: a `Source` its context and buffers, a `Buffer` the context in which it was made, a `Context` the device. The OpenAL object disappears together with its last user. Destroying a `Source` makes the sound silent; destroying a `Buffer` that is playing does not stop anything.
- `Device`, `Context` and `Buffer` are handles: a copy points to the same OpenAL object. You can only move a `Source`.
- A `Buffer` works in all contexts of its device. On another device this is the error `invalid_name`.
- **Only mono sounds get a place in 3D space.** Stereo and more channels play as they were recorded: the position of the source then does not change the direction.
- The axes: x to the right, y up, z to the back. By default the listener stands at `{0, 0, 0}` and looks towards `{0, 0, -1}`.
- `play()` on a playing source starts from the beginning, on a paused one it goes on. With nothing to play the source goes to `Stopped`, without an error.
- In a stopped source all buffers from the queue count as played, also those added later, and `play()` starts from the beginning of the queue. When a stream runs empty, first `clearBuffers()`, then `queue()` and `play()`, as in the example. If not, the old sound plays a second time.
- `DistanceModel::Off` is `AL_NONE` from C: the volume does not fall with the distance.
- `DistanceModel::Linear` works only after `setMaxDistance` (by default it is the biggest `float`).
- **Threads:** you can use different objects from different threads at the same time, also in one context. Do not use one `Source` or one `LoopbackDevice` from two threads at the same time; `Context::create` on a `LoopbackDevice` counts too, so do not call it during `render`.
- A context has at most 256 sources; the next `Source::create` returns `out_of_memory`, as in C.
- `Hrtf::On` turns on binaural sound for headphones (only stereo output); the HRTF data is built into the library.

</details>

## 🚨 Errors

`result.error()` is `openal::Error { std::error_code code; std::string message; }`. OpenAL has two separate sets of codes with the same numbers and different meanings (`0xA001` is once "wrong name", once "wrong device"). Here they are two types in two categories, and they are never equal to each other:

| Code | When |
|---|---|
| `alc_errc::invalid_value` | there is no such device or no working sound system; a wrong sample rate or channel layout of a `LoopbackDevice`; `render` with an incomplete frame |
| `alc_errc::invalid_device` | a `Device` after a move; the sound card disappeared |
| `alc_errc::invalid_context` | a `Context` after a move |
| `alc_errc::out_of_memory` | OpenAL Soft did not get memory for a device or a context |
| `errc::invalid_value` | a negative volume, NaN, infinity; a position, velocity or orientation with a number over 1e18; the samples are not full frames; `rate` below 1; over `INT_MAX` bytes in a buffer |
| `errc::invalid_operation` | `setBuffer` or `clearBuffers` on a playing or paused source; `queue` after `setBuffer` without `clearBuffers`; a buffer in another format than the rest of the queue |
| `errc::invalid_name` | a `Source` or a `Buffer` after a move; a buffer from another device |
| `errc::invalid_enum` | `Channels` from a number that OpenAL does not know |
| `errc::out_of_memory` | no memory for samples or a source; over 256 sources |

The categories are `openal::category()` (`"openal"`) and `openal::alc_category()` (`"openal-alc"`). OpenAL Soft only writes a few internal failures to its log, without a code; the wrapper then returns `std::errc::state_not_recoverable`. The library itself prints the details of every error after you set the environment variable `ALSOFT_LOGLEVEL=3`.

## 🔍 Differences from the C API

The test calls the raw C API and the wrapper on the same data and compares error codes, the state of sources and the mixed samples (byte by byte): about 40 thousand comparisons, with 18 thousand random calls among them, good and bad, in random order. The differences are there on purpose:

<details>
<summary><b>Show all 9 differences</b></summary>
<br>

1. **An old error is never reported for a new call.** `alGetError` remembers the first error until somebody reads it. The wrapper clears this state before each call.
2. **No memory is an error.** In OpenAL Soft 1.25.2 `alBufferData`, `alSourceQueueBuffers` and `alSourcei(AL_BUFFER)` only write to the log when there is no memory, and `alGetError` returns `AL_NO_ERROR`: the buffer stays empty, and the queue does not change. The wrapper checks this and returns `out_of_memory`.
3. **A buffer from another device** is `invalid_name`. The numbers of buffers are separate for each device, so C would silently play another buffer with the same number.
4. **You cannot delete a buffer in use.** C returns `AL_INVALID_OPERATION` and leaves the cleaning to the caller. The wrapper deletes the buffer itself when the last source lets it go.
5. **A length over `INT_MAX`** (bytes of a buffer, frames in `render`) is `invalid_value`. In C it wraps around.
6. **A `LoopbackDevice` has its format at once.** In C it is stereo `float` until the first context is created, so `alcRenderSamplesSOFT` writes outside a buffer prepared for a smaller format.
7. **`Device::open()` does not pretend to play.** When no sound system works, `alcOpenDevice(NULL)` silently opens the device "No Output", which plays nowhere, and reports no error. The wrapper then returns `invalid_value`. You can still open the silent device by name: `Device::open("No Output")`.
8. **A position, velocity or orientation with a number over 1e18** is `invalid_value`. C accepts every finite number, but it squares it, and from about 1.8e19 it becomes infinity: the sound loses its direction and can be 500 times too loud. Near the biggest `float` C hangs in the mixing or, with HRTF on, reads outside an array.
9. **An object after a move** returns an error. C would read from `NULL`.

</details>

## 🔧 For developers

<details>
<summary><b>Build and test</b></summary>
<br>

You need CMake 3.24 or newer and a compiler that knows C++20: OpenAL Soft is written in C++20 and is always compiled like this, but your project and the header of the wrapper can stay in C++17. CMake downloads OpenAL Soft with FetchContent (git, the release tag from the first `GIT_TAG` in `CMakeLists.txt`) and builds a static library, without programs, examples, data files and the old EAX. It also downloads two headers that replace missing types in C++17: [tl::expected](https://github.com/TartanLlama/expected) v1.3.1 and [span-lite](https://github.com/martinmoene/span-lite) v0.11.0. C++23 does not use them.

In the downloaded OpenAL Soft 1.25.2 CMake changes one line of `alc/alc.cpp` (`cmake/patch-openal-soft.cmake`): MSVC 19.52 does not compile it. The authors corrected it in the same way, but not in a release yet; in a newer version the patch does nothing. When you give your own source with `FETCHCONTENT_SOURCE_DIR_OPENAL_SOFT`, CMake does not change it.

One file of OpenAL Soft takes the compiler over 0.5 GB of memory, and `cmake --build --parallel` with a Makefile starts all of them at once (about 95). On Linux `cmake/compile-slot.sh` makes sure that at most one runs for each core.

**Linux:** OpenAL Soft turns on only those sound systems whose developer files it finds during the configuration. Without any, the library builds but does not play on a card: CMake then shows a warning, and `Device::open()` returns an error (`LoopbackDevice` works). On Debian and Ubuntu install them before the configuration:

```sh
sudo apt install libpipewire-0.3-dev libpulse-dev libasound2-dev
```

On Windows you do not need to install anything (WASAPI).

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
```

```powershell
cmake --build build --config Release
```

```powershell
ctest --test-dir build -C Release --output-on-failure
```

The tests play nothing and do not open a sound card: they mix to memory, and check `Device::open` on the silent driver `null`.

</details>

<details>
<summary><b>CI</b></summary>
<br>

- **CI** (`.github/workflows/ci.yml`) builds the project and runs the tests on every push to `main` and every PR: GCC and Clang on Ubuntu, MSVC on Windows, in Debug and Release (C++23), GCC in C++17, and GCC with ASan and UBSan (leaks, double free, access outside a buffer, undefined behavior). After the tests it installs the package and builds `test/consumer` with `find_package`, like another project would.
- **Upstream** (`.github/workflows/upstream.yml`) checks every Monday if there is a newer OpenAL Soft release tag. If yes, it updates the first `GIT_TAG`, builds, runs the tests and opens an issue `Upstream <tag>: tests passed/failed` with the result and a ready change for `CMakeLists.txt` (one issue for each release). You can also start it by hand (Actions → Upstream → Run workflow).

</details>

## 🚧 Limits

- Not supported: effects and filters (EFX: reverb, damping), a choice of the HRTF set, recording, events and callbacks, loading sound files, the playing position (`AL_SEC_OFFSET`), a direction cone, and reading properties. With `context.native()` and `source.id()` you can call the C functions with `Direct` in the name, e.g. `alSourcefDirect(context.native(), source.id(), AL_SEC_OFFSET, 1.5f)`.
- When the sound card disappears, sources go to `Stopped`; the wrapper does not change to another card itself. Open the `Device` again.
- For a `LoopbackDevice`, and for a `Device` with `Hrtf::On`/`Off`, creating a second context on the same device configures it again, which can give a short break in the sound of the first. C works like this.
- A configuration file of the user (`alsoft.ini`, `alsoft.conf`) and the variables `ALSOFT_*` also change how OpenAL Soft works.
- When there is no memory, OpenAL Soft can end the program itself: it allocates memory in a constructor of a source marked `noexcept`. A failed allocation in `play()`, `pause()` and `stop()` is only written to the log; `state()` shows the effect.
- **Destroy all objects before the end of `main` and before `std::exit()`**, also those in global and static variables (e.g. `context.reset()` for a `std::optional`). On MinGW a program in which a `Context` was left often ends with an abort (`Assertion '__e != 16' failed`): a thread of OpenAL Soft then waits on a libstdc++ object that is already disappearing.
- Do not create them before `main` either: the order of initialization against the variables of OpenAL Soft is not defined.

## 📄 License

OpenAL Soft uses the **LGPL version 2 or newer** (file `COPYING` in its source) and is linked **statically** here. You can distribute your program on your own terms, also without the source code, but together with it you must:

- write that it uses OpenAL Soft, and add the text of the LGPL;
- make available the source of the OpenAL Soft version that you use, together with your changes, if you made any;
- make it possible for the user to replace OpenAL Soft with their own version. With static linking this means: give them the object files (`.obj`, `.o`) or the source of the program, so that they can link it again, and do not forbid this in your license.

If you do not want the last point, use OpenAL Soft as a separate dynamic library (this project does not build it). Using the program yourself, without distributing it, requires nothing. This is a summary, not legal advice.

OpenAL Soft also has parts with BSD and MIT style licenses (pffft, fmt, GSL; the license files are in its source). The wrapper itself uses the MIT license (file `LICENSE`). The two C++17 headers installed with the package have their own licenses: tl::expected CC0, span-lite Boost Software License 1.0.

---

🤖 AI model used: Claude Opus 5.6 eXtra
