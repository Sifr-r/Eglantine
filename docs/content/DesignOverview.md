# Design Overview

> **HLE Emulation**
>
> Modern game consoles require heavy power to be emulated appropriately. This is why the emulator uses an approach known as HLE (High-Level-Emulation), in a nutshell: Instead of accurately emulating every subsystem that forms part of a component, emulate the resulting visible I/O interface instead.

For example, take a disk write, instead of emulating a proper SD card we instead use the C++ standard library for I/O. Additionally we use the abstractions provided by the `fs` service to "lie" to programs about certain SD card properties. Notably this includes making up sizes for the fake SD card, giving "realistic" values or expected outputs for a given card, and so on. And instead of writing to an actual SD card, the emulator simply writes to a file.

This also means grand part of the emulator consists of just re-implementing firmware but using HLE primitives; for example audio doesn't go to an emulated audio device, but rather gets processed on the fly by a dedicated service and then passed to SDL3/cubeb/etc.

As such, many of the systems implemented are not 100% accurate to the original software, but they're "good enough" to pass as being so. While we do strive to maintain high compatibility (especially with homebrew), there are realistic limitations to these approaches.

No formal fuzzing or formal verification has been done on the emulator as a whole, this means there may be hundreds of bugs hiding in each subsystem. As such, output may also not correctly match due to those aforementioned issues.

## src/android/

Android frontend powered by SDL3's upstream Activity, Rust ([rust/apps/eglantine_android](../../rust/apps/eglantine_android)), and C++ ([src/android/app/native](../../src/android/app/native)), packaged with Groovy Gradle.

## src/audio_core/

Handles everything related to audio, this is where most of the filtering and processing occurs (CPU intensive task!).

## src/common/

The [common](../../src/common) folder contains just your basic polyfills for whatever missing functionality. We heavily encourage new PRs to make use of one of the dependencies, or the standard C++ library. Minimizing the amount of things we reinvent the wheel for is always a good thing.

## Emulation cores

[Switch 1](../../src/emulation/nx1/core) and [Switch 2](../../src/emulation/nx2/core) build separate core libraries. Each owns its guest system, kernel, services, and loaders. The [architecture map](../../ARCHITECTURE.md#task-map) lists the build targets and source entry points.

## src/dynarmic/

See [Dynarmic](./dynarmic/README.md).

## src/hid_core/

Input, joysticks, controllers and everything related to input devices.

## Shader recompilers

The [Switch 1 recompiler](../../src/emulation/nx1/shader_recompiler) translates Maxwell assembly to SPIR-V, GLSL, or GLASM. The [Switch 2 recompiler](../../src/emulation/nx2/shader_recompiler) also handles Ampere SM86 shaders. See the [shader recompiler knowledge card](../knowledge/shader_recompiler.md) for the translation paths.

## Video cores

The [Switch 1](../../src/emulation/nx1/video_core) and [Switch 2](../../src/emulation/nx2/video_core) video cores own GPU state, caches, and renderers. They also contain host shaders for operations such as depth-format copies and post-processing.

Both cores provide Null and Vulkan backends. Builds with OpenGL support also provide an OpenGL backend.

See [NVIDIA GPU](./NvidiaGpu.md).
