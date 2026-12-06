// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <functional>
#include <string_view>

#include "common/common_types.h"
#include "common/input.h"

#include "input_common/input_engine.h"
#include "input_common/input_poller.h"

namespace InputCommon {

namespace {

PadIdentifier ParsePadIdentifier(const Common::ParamPackage& params) {
    return {
        .guid = Common::UUID{params.Get("guid", "")},
        .port = static_cast<std::size_t>(params.Get("port", 0)),
        .pad = static_cast<std::size_t>(params.Get("pad", 0)),
    };
}

struct AxisPropertySpec {
    float default_deadzone{0.0f};
    float default_range{1.0f};
    float max_range{1.50f};
    std::string_view offset_key{"offset"};
    std::string_view invert_key{"invert"};
    enum class InvertMode {
        StringEqualsMinus,
        StringNotEqualsPlus,
        BoolNonZero,
    };
    InvertMode invert_mode{InvertMode::StringEqualsMinus};
    bool parse_button_flags{false};
};

Common::Input::AnalogProperties ParseAxisProperties(const Common::ParamPackage& params,
                                                    const AxisPropertySpec& spec) {
    bool inverted = false;
    switch (spec.invert_mode) {
    case AxisPropertySpec::InvertMode::StringEqualsMinus:
        inverted = params.Get(std::string{spec.invert_key}, "+") == "-";
        break;
    case AxisPropertySpec::InvertMode::StringNotEqualsPlus:
        inverted = params.Get(std::string{spec.invert_key}, "+") != "+";
        break;
    case AxisPropertySpec::InvertMode::BoolNonZero:
        inverted = params.Get(std::string{spec.invert_key}, false) != 0;
        break;
    }

    Common::Input::AnalogProperties properties{
        .deadzone = std::clamp(params.Get("deadzone", spec.default_deadzone), 0.0f, 1.0f),
        .range = std::clamp(params.Get("range", spec.default_range), 0.25f, spec.max_range),
        .threshold = std::clamp(params.Get("threshold", 0.5f), 0.0f, 1.0f),
        .offset = std::clamp(params.Get(std::string{spec.offset_key}, 0.0f), -1.0f, 1.0f),
        .inverted = inverted,
    };
    if (spec.parse_button_flags) {
        properties.inverted_button = params.Get("inverted", false) != 0;
        properties.toggle = params.Get("toggle", false) != 0;
    }
    return properties;
}

class EngineInputDeviceBase : public Common::Input::InputDevice {
protected:
    explicit EngineInputDeviceBase(PadIdentifier identifier_, InputEngine* input_engine_)
        : identifier(identifier_), input_engine(input_engine_) {}

    ~EngineInputDeviceBase() override {
        for (std::size_t i = 0; i < callback_count; ++i) {
            input_engine->DeleteCallback(callback_keys[i]);
        }
    }

    void RegisterCallback(EngineInputType type, int index, UpdateCallback key_callback) {
        const InputIdentifier input_identifier{
            .identifier = identifier,
            .type = type,
            .index = index,
            .callback = std::move(key_callback),
        };
        callback_keys[callback_count++] = input_engine->SetCallback(input_identifier);
    }

    const PadIdentifier identifier;
    InputEngine* input_engine;

private:
    std::array<int, 3> callback_keys{};
    std::size_t callback_count{0};
};

template <typename StatusT, Common::Input::InputType InputTypeValue, EngineInputType EngineTypeValue>
class SingleInputAdapter final : public EngineInputDeviceBase {
public:
    using QueryFn = std::function<StatusT(InputEngine*, const PadIdentifier&)>;
    using BuildStatusFn = std::function<Common::Input::CallbackStatus(const StatusT&)>;
    using ChangedFn = std::function<bool(const StatusT&, StatusT&)>;

    explicit SingleInputAdapter(PadIdentifier identifier_, int index_, InputEngine* input_engine_,
                                  QueryFn query_fn_, BuildStatusFn build_status_fn_,
                                  ChangedFn changed_fn_ = {}, StatusT initial_last_value_ = {},
                                  bool enable_force_update_ = true)
        : EngineInputDeviceBase(identifier_, input_engine_),
          query_fn(std::move(query_fn_)),
          build_status_fn(std::move(build_status_fn_)),
          changed_fn(std::move(changed_fn_)),
          last_value(std::move(initial_last_value_)),
          enable_force_update(enable_force_update_) {
        RegisterCallback(EngineTypeValue, index_, UpdateCallback{[this]() { OnChange(); }});
    }

    void ForceUpdate() override {
        if (!enable_force_update) {
            Common::Input::InputDevice::ForceUpdate();
            return;
        }
        const StatusT raw = query_fn(input_engine, identifier);
        if (changed_fn) {
            changed_fn(raw, last_value);
        }
        TriggerOnChange(build_status_fn(raw));
    }

    void OnChange() {
        const StatusT raw = query_fn(input_engine, identifier);
        if (!changed_fn || changed_fn(raw, last_value)) {
            TriggerOnChange(build_status_fn(raw));
        }
    }

private:
    QueryFn query_fn;
    BuildStatusFn build_status_fn;
    ChangedFn changed_fn;
    StatusT last_value{};
    bool enable_force_update;
};

} // namespace

class DummyInput final : public Common::Input::InputDevice {
public:
    explicit DummyInput() = default;
};

class InputFromStick final : public EngineInputDeviceBase {
public:
    explicit InputFromStick(PadIdentifier identifier_, int axis_x_, int axis_y_,
                            Common::Input::AnalogProperties properties_x_,
                            Common::Input::AnalogProperties properties_y_,
                            InputEngine* input_engine_)
        : EngineInputDeviceBase(identifier_, input_engine_),
          axis_x(axis_x_), axis_y(axis_y_), properties_x(properties_x_),
          properties_y(properties_y_),
          invert_axis_y{input_engine_->GetEngineName() == "sdl"} {
        UpdateCallback engine_callback{[this]() { OnChange(); }};
        RegisterCallback(EngineInputType::Analog, axis_x, engine_callback);
        RegisterCallback(EngineInputType::Analog, axis_y, engine_callback);
    }

    Common::Input::StickStatus GetStatus() const {
        Common::Input::StickStatus status;
        status.x = {
            .raw_value = input_engine->GetAxis(identifier, axis_x),
            .properties = properties_x,
        };
        status.y = {
            .raw_value = input_engine->GetAxis(identifier, axis_y),
            .properties = properties_y,
        };
        // This is a workaround to keep compatibility with old yuzu versions. Vertical axis is
        // inverted on SDL compared to Nintendo
        if (invert_axis_y) {
            status.y.raw_value = -status.y.raw_value;
        }
        return status;
    }

    void ForceUpdate() override {
        const Common::Input::CallbackStatus status{
            .type = Common::Input::InputType::Stick,
            .stick_status = GetStatus(),
        };

        last_axis_x_value = status.stick_status.x.raw_value;
        last_axis_y_value = status.stick_status.y.raw_value;
        TriggerOnChange(status);
    }

    void OnChange() {
        const Common::Input::CallbackStatus status{
            .type = Common::Input::InputType::Stick,
            .stick_status = GetStatus(),
        };

        if (status.stick_status.x.raw_value != last_axis_x_value ||
            status.stick_status.y.raw_value != last_axis_y_value) {
            last_axis_x_value = status.stick_status.x.raw_value;
            last_axis_y_value = status.stick_status.y.raw_value;
            TriggerOnChange(status);
        }
    }

private:
    const int axis_x;
    const int axis_y;
    const Common::Input::AnalogProperties properties_x;
    const Common::Input::AnalogProperties properties_y;
    float last_axis_x_value{0.0f};
    float last_axis_y_value{0.0f};
    const bool invert_axis_y;
};

class InputFromTouch final : public EngineInputDeviceBase {
public:
    explicit InputFromTouch(PadIdentifier identifier_, int button_, bool toggle_, bool inverted_,
                            int axis_x_, int axis_y_, Common::Input::AnalogProperties properties_x_,
                            Common::Input::AnalogProperties properties_y_,
                            InputEngine* input_engine_)
        : EngineInputDeviceBase(identifier_, input_engine_),
          button(button_), toggle(toggle_), inverted(inverted_),
          axis_x(axis_x_), axis_y(axis_y_), properties_x(properties_x_),
          properties_y(properties_y_) {
        UpdateCallback engine_callback{[this]() { OnChange(); }};
        RegisterCallback(EngineInputType::Button, button, engine_callback);
        RegisterCallback(EngineInputType::Analog, axis_x, engine_callback);
        RegisterCallback(EngineInputType::Analog, axis_y, engine_callback);
    }

    Common::Input::TouchStatus GetStatus() const {
        Common::Input::TouchStatus status{};
        status.pressed = {
            .value = input_engine->GetButton(identifier, button),
            .inverted = inverted,
            .toggle = toggle,
        };
        status.x = {
            .raw_value = input_engine->GetAxis(identifier, axis_x),
            .properties = properties_x,
        };
        status.y = {
            .raw_value = input_engine->GetAxis(identifier, axis_y),
            .properties = properties_y,
        };
        return status;
    }

    void OnChange() {
        const Common::Input::CallbackStatus status{
            .type = Common::Input::InputType::Touch,
            .touch_status = GetStatus(),
        };

        if (status.touch_status.x.raw_value != last_axis_x_value ||
            status.touch_status.y.raw_value != last_axis_y_value ||
            status.touch_status.pressed.value != last_button_value) {
            last_axis_x_value = status.touch_status.x.raw_value;
            last_axis_y_value = status.touch_status.y.raw_value;
            last_button_value = status.touch_status.pressed.value;
            TriggerOnChange(status);
        }
    }

private:
    const int button;
    const bool toggle;
    const bool inverted;
    const int axis_x;
    const int axis_y;
    const Common::Input::AnalogProperties properties_x;
    const Common::Input::AnalogProperties properties_y;
    bool last_button_value{false};
    float last_axis_x_value{0.0f};
    float last_axis_y_value{0.0f};
};

class InputFromTrigger final : public EngineInputDeviceBase {
public:
    explicit InputFromTrigger(PadIdentifier identifier_, int button_, bool toggle_, bool inverted_,
                              int axis_, Common::Input::AnalogProperties properties_,
                              InputEngine* input_engine_)
        : EngineInputDeviceBase(identifier_, input_engine_),
          button(button_), toggle(toggle_), inverted(inverted_),
          axis(axis_), properties(properties_) {
        UpdateCallback engine_callback{[this]() { OnChange(); }};
        RegisterCallback(EngineInputType::Button, button, engine_callback);
        RegisterCallback(EngineInputType::Analog, axis, engine_callback);
    }

    Common::Input::TriggerStatus GetStatus() const {
        const Common::Input::AnalogStatus analog_status{
            .raw_value = input_engine->GetAxis(identifier, axis),
            .properties = properties,
        };
        const Common::Input::ButtonStatus button_status{
            .value = input_engine->GetButton(identifier, button),
            .inverted = inverted,
            .toggle = toggle,
        };
        return {
            .analog = analog_status,
            .pressed = button_status,
        };
    }

    void OnChange() {
        const Common::Input::CallbackStatus status{
            .type = Common::Input::InputType::Trigger,
            .trigger_status = GetStatus(),
        };

        if (status.trigger_status.analog.raw_value != last_axis_value ||
            status.trigger_status.pressed.value != last_button_value) {
            last_axis_value = status.trigger_status.analog.raw_value;
            last_button_value = status.trigger_status.pressed.value;
            TriggerOnChange(status);
        }
    }

private:
    const int button;
    const bool toggle;
    const bool inverted;
    const int axis;
    const Common::Input::AnalogProperties properties;
    bool last_button_value{false};
    float last_axis_value{0.0f};
};

class InputFromAxisMotion final : public EngineInputDeviceBase {
public:
    explicit InputFromAxisMotion(PadIdentifier identifier_, int axis_x_, int axis_y_, int axis_z_,
                                 Common::Input::AnalogProperties properties_x_,
                                 Common::Input::AnalogProperties properties_y_,
                                 Common::Input::AnalogProperties properties_z_,
                                 InputEngine* input_engine_)
        : EngineInputDeviceBase(identifier_, input_engine_),
          axis_x(axis_x_), axis_y(axis_y_), axis_z(axis_z_),
          properties_x(properties_x_), properties_y(properties_y_), properties_z(properties_z_) {
        UpdateCallback engine_callback{[this]() { OnChange(); }};
        RegisterCallback(EngineInputType::Analog, axis_x, engine_callback);
        RegisterCallback(EngineInputType::Analog, axis_y, engine_callback);
        RegisterCallback(EngineInputType::Analog, axis_z, engine_callback);
    }

    Common::Input::MotionStatus GetStatus() const {
        Common::Input::MotionStatus status{};
        status.gyro.x = {
            .raw_value = input_engine->GetAxis(identifier, axis_x),
            .properties = properties_x,
        };
        status.gyro.y = {
            .raw_value = input_engine->GetAxis(identifier, axis_y),
            .properties = properties_y,
        };
        status.gyro.z = {
            .raw_value = input_engine->GetAxis(identifier, axis_z),
            .properties = properties_z,
        };
        status.delta_timestamp = 1000;
        status.force_update = true;
        return status;
    }

    void ForceUpdate() override {
        const Common::Input::CallbackStatus status{
            .type = Common::Input::InputType::Motion,
            .motion_status = GetStatus(),
        };

        last_axis_x_value = status.motion_status.gyro.x.raw_value;
        last_axis_y_value = status.motion_status.gyro.y.raw_value;
        last_axis_z_value = status.motion_status.gyro.z.raw_value;
        TriggerOnChange(status);
    }

    void OnChange() {
        const Common::Input::CallbackStatus status{
            .type = Common::Input::InputType::Motion,
            .motion_status = GetStatus(),
        };

        if (status.motion_status.gyro.x.raw_value != last_axis_x_value ||
            status.motion_status.gyro.y.raw_value != last_axis_y_value ||
            status.motion_status.gyro.z.raw_value != last_axis_z_value) {
            last_axis_x_value = status.motion_status.gyro.x.raw_value;
            last_axis_y_value = status.motion_status.gyro.y.raw_value;
            last_axis_z_value = status.motion_status.gyro.z.raw_value;
            TriggerOnChange(status);
        }
    }

private:
    const int axis_x;
    const int axis_y;
    const int axis_z;
    const Common::Input::AnalogProperties properties_x;
    const Common::Input::AnalogProperties properties_y;
    const Common::Input::AnalogProperties properties_z;
    float last_axis_x_value{0.0f};
    float last_axis_y_value{0.0f};
    float last_axis_z_value{0.0f};
};

class OutputFromIdentifier final : public Common::Input::OutputDevice {
public:
    explicit OutputFromIdentifier(PadIdentifier identifier_, InputEngine* input_engine_)
        : identifier(identifier_), input_engine(input_engine_) {}

    Common::Input::DriverResult SetLED(const Common::Input::LedStatus& led_status) override {
        return input_engine->SetLeds(identifier, led_status);
    }

    Common::Input::DriverResult SetVibration(
        const Common::Input::VibrationStatus& vibration_status) override {
        return input_engine->SetVibration(identifier, vibration_status);
    }

    bool IsVibrationEnabled() override {
        return input_engine->IsVibrationEnabled(identifier);
    }

    Common::Input::DriverResult SetPollingMode(Common::Input::PollingMode polling_mode) override {
        return input_engine->SetPollingMode(identifier, polling_mode);
    }

    Common::Input::DriverResult SetCameraFormat(
        Common::Input::CameraFormat camera_format) override {
        return input_engine->SetCameraFormat(identifier, camera_format);
    }

    Common::Input::NfcState SupportsNfc() const override {
        return input_engine->SupportsNfc(identifier);
    }

    Common::Input::NfcState StartNfcPolling() override {
        return input_engine->StartNfcPolling(identifier);
    }

    Common::Input::NfcState StopNfcPolling() override {
        return input_engine->StopNfcPolling(identifier);
    }

    Common::Input::NfcState ReadAmiiboData(std::vector<u8>& out_data) override {
        return input_engine->ReadAmiiboData(identifier, out_data);
    }

    Common::Input::NfcState WriteNfcData(const std::vector<u8>& data) override {
        return input_engine->WriteNfcData(identifier, data);
    }

    Common::Input::NfcState ReadMifareData(const Common::Input::MifareRequest& request,
                                           Common::Input::MifareRequest& out_data) override {
        return input_engine->ReadMifareData(identifier, request, out_data);
    }

    Common::Input::NfcState WriteMifareData(const Common::Input::MifareRequest& request) override {
        return input_engine->WriteMifareData(identifier, request);
    }

private:
    const PadIdentifier identifier;
    InputEngine* input_engine;
};

std::unique_ptr<Common::Input::InputDevice> InputFactory::CreateButtonDevice(
    const Common::ParamPackage& params) {
    const PadIdentifier identifier = ParsePadIdentifier(params);
    const auto button_id = params.Get("button", 0);
    const auto keyboard_key = params.Get("code", 0);
    const auto toggle = params.Get("toggle", false) != 0;
    const auto inverted = params.Get("inverted", false) != 0;
    const auto turbo = params.Get("turbo", false) != 0;
    input_engine->PreSetController(identifier);
    input_engine->PreSetButton(identifier, button_id);
    input_engine->PreSetButton(identifier, keyboard_key);
    const int active_button = keyboard_key != 0 ? keyboard_key : button_id;
    using Adapter =
        SingleInputAdapter<Common::Input::ButtonStatus, Common::Input::InputType::Button,
                           EngineInputType::Button>;
    return std::make_unique<Adapter>(
        identifier, active_button, input_engine.get(),
        [active_button, inverted, toggle, turbo](InputEngine* engine, const PadIdentifier& id) {
            return Common::Input::ButtonStatus{
                .value = engine->GetButton(id, active_button),
                .inverted = inverted,
                .toggle = toggle,
                .turbo = turbo,
            };
        },
        [](const Common::Input::ButtonStatus& status) {
            return Common::Input::CallbackStatus{
                .type = Common::Input::InputType::Button,
                .button_status = status,
            };
        },
        [](const Common::Input::ButtonStatus& next, Common::Input::ButtonStatus& last) {
            if (next.value == last.value) {
                return false;
            }
            last = next;
            return true;
        });
}

std::unique_ptr<Common::Input::InputDevice> InputFactory::CreateHatButtonDevice(
    const Common::ParamPackage& params) {
    const PadIdentifier identifier = ParsePadIdentifier(params);
    const auto button_id = params.Get("hat", 0);
    const auto direction = input_engine->GetHatButtonId(params.Get("direction", ""));
    const auto toggle = params.Get("toggle", false) != 0;
    const auto inverted = params.Get("inverted", false) != 0;
    const auto turbo = params.Get("turbo", false) != 0;

    input_engine->PreSetController(identifier);
    input_engine->PreSetHatButton(identifier, button_id);
    using Adapter =
        SingleInputAdapter<Common::Input::ButtonStatus, Common::Input::InputType::Button,
                           EngineInputType::HatButton>;
    return std::make_unique<Adapter>(
        identifier, button_id, input_engine.get(),
        [button_id, direction, inverted, toggle, turbo](InputEngine* engine,
                                                        const PadIdentifier& id) {
            return Common::Input::ButtonStatus{
                .value = engine->GetHatButton(id, button_id, direction),
                .inverted = inverted,
                .toggle = toggle,
                .turbo = turbo,
            };
        },
        [](const Common::Input::ButtonStatus& status) {
            return Common::Input::CallbackStatus{
                .type = Common::Input::InputType::Button,
                .button_status = status,
            };
        },
        [](const Common::Input::ButtonStatus& next, Common::Input::ButtonStatus& last) {
            if (next.value == last.value) {
                return false;
            }
            last = next;
            return true;
        });
}

std::unique_ptr<Common::Input::InputDevice> InputFactory::CreateStickDevice(
    const Common::ParamPackage& params) {
    const PadIdentifier identifier = ParsePadIdentifier(params);
    const auto axis_x = params.Get("axis_x", 0);
    const auto properties_x = ParseAxisProperties(
        params, {.default_deadzone = 0.15f,
                 .default_range = 0.95f,
                 .offset_key = "offset_x",
                 .invert_key = "invert_x",
                 .invert_mode = AxisPropertySpec::InvertMode::StringEqualsMinus});

    const auto axis_y = params.Get("axis_y", 1);
    const auto properties_y = ParseAxisProperties(
        params, {.default_deadzone = 0.15f,
                 .default_range = 0.95f,
                 .offset_key = "offset_y",
                 .invert_key = "invert_y",
                 .invert_mode = AxisPropertySpec::InvertMode::StringNotEqualsPlus});
    input_engine->PreSetController(identifier);
    input_engine->PreSetAxis(identifier, axis_x);
    input_engine->PreSetAxis(identifier, axis_y);
    return std::make_unique<InputFromStick>(identifier, axis_x, axis_y, properties_x, properties_y,
                                            input_engine.get());
}

std::unique_ptr<Common::Input::InputDevice> InputFactory::CreateAnalogDevice(
    const Common::ParamPackage& params) {
    const PadIdentifier identifier = ParsePadIdentifier(params);
    const auto axis = params.Get("axis", 0);
    const auto properties = ParseAxisProperties(
        params, {.default_deadzone = 0.0f,
                 .default_range = 1.0f,
                 .offset_key = "offset",
                 .invert_key = "invert",
                 .invert_mode = AxisPropertySpec::InvertMode::StringEqualsMinus,
                 .parse_button_flags = true});
    input_engine->PreSetController(identifier);
    input_engine->PreSetAxis(identifier, axis);
    using Adapter =
        SingleInputAdapter<Common::Input::AnalogStatus, Common::Input::InputType::Analog,
                           EngineInputType::Analog>;
    return std::make_unique<Adapter>(
        identifier, axis, input_engine.get(),
        [axis, properties](InputEngine* engine, const PadIdentifier& id) {
            return Common::Input::AnalogStatus{
                .raw_value = engine->GetAxis(id, axis),
                .properties = properties,
            };
        },
        [](const Common::Input::AnalogStatus& status) {
            return Common::Input::CallbackStatus{
                .type = Common::Input::InputType::Analog,
                .analog_status = status,
            };
        },
        [](const Common::Input::AnalogStatus& next, Common::Input::AnalogStatus& last) {
            if (next.raw_value == last.raw_value) {
                return false;
            }
            last = next;
            return true;
        },
        Common::Input::AnalogStatus{}, false);
}

std::unique_ptr<Common::Input::InputDevice> InputFactory::CreateTriggerDevice(
    const Common::ParamPackage& params) {
    const PadIdentifier identifier = ParsePadIdentifier(params);
    const auto button = params.Get("button", 0);
    const auto toggle = params.Get("toggle", false) != 0;
    const auto inverted = params.Get("inverted", false) != 0;

    const auto axis = params.Get("axis", 0);
    const auto properties = ParseAxisProperties(
        params, {.default_deadzone = 0.0f,
                 .default_range = 1.0f,
                 .max_range = 2.50f,
                 .offset_key = "offset",
                 .invert_key = "invert",
                 .invert_mode = AxisPropertySpec::InvertMode::BoolNonZero});
    input_engine->PreSetController(identifier);
    input_engine->PreSetAxis(identifier, axis);
    input_engine->PreSetButton(identifier, button);
    return std::make_unique<InputFromTrigger>(identifier, button, toggle, inverted, axis,
                                              properties, input_engine.get());
}

std::unique_ptr<Common::Input::InputDevice> InputFactory::CreateTouchDevice(
    const Common::ParamPackage& params) {
    const PadIdentifier identifier = ParsePadIdentifier(params);
    const auto button = params.Get("button", 0);
    const auto toggle = params.Get("toggle", false) != 0;
    const auto inverted = params.Get("inverted", false) != 0;

    const auto axis_x = params.Get("axis_x", 0);
    const auto properties_x = ParseAxisProperties(
        params, {.default_deadzone = 0.0f,
                 .default_range = 1.0f,
                 .offset_key = "offset_x",
                 .invert_key = "invert_x",
                 .invert_mode = AxisPropertySpec::InvertMode::StringEqualsMinus});

    const auto axis_y = params.Get("axis_y", 1);
    const auto properties_y = ParseAxisProperties(
        params, {.default_deadzone = 0.0f,
                 .default_range = 1.0f,
                 .offset_key = "offset_y",
                 .invert_key = "invert_y",
                 .invert_mode = AxisPropertySpec::InvertMode::BoolNonZero});
    input_engine->PreSetController(identifier);
    input_engine->PreSetAxis(identifier, axis_x);
    input_engine->PreSetAxis(identifier, axis_y);
    input_engine->PreSetButton(identifier, button);
    return std::make_unique<InputFromTouch>(identifier, button, toggle, inverted, axis_x, axis_y,
                                            properties_x, properties_y, input_engine.get());
}

std::unique_ptr<Common::Input::InputDevice> InputFactory::CreateBatteryDevice(
    const Common::ParamPackage& params) {
    const PadIdentifier identifier = ParsePadIdentifier(params);
    input_engine->PreSetController(identifier);
    using Adapter =
        SingleInputAdapter<Common::Input::BatteryStatus, Common::Input::InputType::Battery,
                           EngineInputType::Battery>;
    return std::make_unique<Adapter>(
        identifier, 0, input_engine.get(),
        [](InputEngine* engine, const PadIdentifier& id) { return engine->GetBattery(id); },
        [](const Common::Input::BatteryStatus& status) {
            return Common::Input::CallbackStatus{
                .type = Common::Input::InputType::Battery,
                .battery_status = status,
            };
        },
        [](const Common::Input::BatteryStatus& next, Common::Input::BatteryStatus& last) {
            if (next == last) {
                return false;
            }
            last = next;
            return true;
        },
        Common::Input::BatteryStatus::Charging);
}

std::unique_ptr<Common::Input::InputDevice> InputFactory::CreateColorDevice(
    const Common::ParamPackage& params) {
    const PadIdentifier identifier = ParsePadIdentifier(params);
    input_engine->PreSetController(identifier);
    using Adapter =
        SingleInputAdapter<Common::Input::BodyColorStatus, Common::Input::InputType::Color,
                           EngineInputType::Color>;
    return std::make_unique<Adapter>(
        identifier, 0, input_engine.get(),
        [](InputEngine* engine, const PadIdentifier& id) { return engine->GetColor(id); },
        [](const Common::Input::BodyColorStatus& status) {
            return Common::Input::CallbackStatus{
                .type = Common::Input::InputType::Color,
                .color_status = status,
            };
        },
        [](const Common::Input::BodyColorStatus& next, Common::Input::BodyColorStatus& last) {
            if (next.body == last.body) {
                return false;
            }
            last = next;
            return true;
        });
}

std::unique_ptr<Common::Input::InputDevice> InputFactory::CreateMotionDevice(
    Common::ParamPackage params) {
    const PadIdentifier identifier = ParsePadIdentifier(params);

    if (params.Has("motion")) {
        const auto motion_sensor = params.Get("motion", 0);
        const auto gyro_threshold = params.Get("threshold", 0.007f);
        input_engine->PreSetController(identifier);
        input_engine->PreSetMotion(identifier, motion_sensor);
        using Adapter =
            SingleInputAdapter<Common::Input::MotionStatus, Common::Input::InputType::Motion,
                               EngineInputType::Motion>;
        return std::make_unique<Adapter>(
            identifier, motion_sensor, input_engine.get(),
            [motion_sensor, gyro_threshold](InputEngine* engine, const PadIdentifier& id) {
                const auto basic_motion = engine->GetMotion(id, motion_sensor);
                Common::Input::MotionStatus status{};
                const Common::Input::AnalogProperties properties = {
                    .deadzone = 0.0f,
                    .range = 1.0f,
                    .threshold = gyro_threshold,
                    .offset = 0.0f,
                };
                status.accel.x = {.raw_value = basic_motion.accel_x, .properties = properties};
                status.accel.y = {.raw_value = basic_motion.accel_y, .properties = properties};
                status.accel.z = {.raw_value = basic_motion.accel_z, .properties = properties};
                status.gyro.x = {.raw_value = basic_motion.gyro_x, .properties = properties};
                status.gyro.y = {.raw_value = basic_motion.gyro_y, .properties = properties};
                status.gyro.z = {.raw_value = basic_motion.gyro_z, .properties = properties};
                status.delta_timestamp = basic_motion.delta_timestamp;
                return status;
            },
            [](const Common::Input::MotionStatus& status) {
                return Common::Input::CallbackStatus{
                    .type = Common::Input::InputType::Motion,
                    .motion_status = status,
                };
            },
            Adapter::ChangedFn{}, Common::Input::MotionStatus{}, false);
    }

    const auto axis_x = params.Get("axis_x", 0);
    const auto properties_x = ParseAxisProperties(
        params, {.default_deadzone = 0.15f,
                 .default_range = 1.0f,
                 .offset_key = "offset_x",
                 .invert_key = "invert_x",
                 .invert_mode = AxisPropertySpec::InvertMode::StringEqualsMinus});

    const auto axis_y = params.Get("axis_y", 1);
    const auto properties_y = ParseAxisProperties(
        params, {.default_deadzone = 0.15f,
                 .default_range = 1.0f,
                 .offset_key = "offset_y",
                 .invert_key = "invert_y",
                 .invert_mode = AxisPropertySpec::InvertMode::StringNotEqualsPlus});

    const auto axis_z = params.Get("axis_z", 1);
    const auto properties_z = ParseAxisProperties(
        params, {.default_deadzone = 0.15f,
                 .default_range = 1.0f,
                 .offset_key = "offset_z",
                 .invert_key = "invert_z",
                 .invert_mode = AxisPropertySpec::InvertMode::StringNotEqualsPlus});
    input_engine->PreSetController(identifier);
    input_engine->PreSetAxis(identifier, axis_x);
    input_engine->PreSetAxis(identifier, axis_y);
    input_engine->PreSetAxis(identifier, axis_z);
    return std::make_unique<InputFromAxisMotion>(identifier, axis_x, axis_y, axis_z, properties_x,
                                                 properties_y, properties_z, input_engine.get());
}

std::unique_ptr<Common::Input::InputDevice> InputFactory::CreateCameraDevice(
    const Common::ParamPackage& params) {
    const PadIdentifier identifier = ParsePadIdentifier(params);
    input_engine->PreSetController(identifier);
    using Adapter =
        SingleInputAdapter<Common::Input::CameraStatus, Common::Input::InputType::IrSensor,
                           EngineInputType::Camera>;
    return std::make_unique<Adapter>(
        identifier, 0, input_engine.get(),
        [](InputEngine* engine, const PadIdentifier& id) { return engine->GetCamera(id); },
        [](const Common::Input::CameraStatus& camera_status) {
            return Common::Input::CallbackStatus{
                .type = Common::Input::InputType::IrSensor,
                .camera_status = camera_status.format,
                .raw_data = camera_status.data,
            };
        });
}

std::unique_ptr<Common::Input::InputDevice> InputFactory::CreateNfcDevice(
    const Common::ParamPackage& params) {
    const PadIdentifier identifier = ParsePadIdentifier(params);
    input_engine->PreSetController(identifier);
    using Adapter = SingleInputAdapter<Common::Input::NfcStatus, Common::Input::InputType::Nfc,
                                       EngineInputType::Nfc>;
    return std::make_unique<Adapter>(
        identifier, 0, input_engine.get(),
        [](InputEngine* engine, const PadIdentifier& id) { return engine->GetNfc(id); },
        [](const Common::Input::NfcStatus& nfc_status) {
            return Common::Input::CallbackStatus{
                .type = Common::Input::InputType::Nfc,
                .nfc_status = nfc_status,
            };
        });
}

InputFactory::InputFactory(std::shared_ptr<InputEngine> input_engine_)
    : input_engine(std::move(input_engine_)) {}

std::unique_ptr<Common::Input::InputDevice> InputFactory::Create(
    const Common::ParamPackage& params) {
    if (params.Has("battery")) {
        return CreateBatteryDevice(params);
    }
    if (params.Has("color")) {
        return CreateColorDevice(params);
    }
    if (params.Has("camera")) {
        return CreateCameraDevice(params);
    }
    if (params.Has("nfc")) {
        return CreateNfcDevice(params);
    }
    if (params.Has("button") && params.Has("axis")) {
        return CreateTriggerDevice(params);
    }
    if (params.Has("button") && params.Has("axis_x") && params.Has("axis_y")) {
        return CreateTouchDevice(params);
    }
    if (params.Has("button") || params.Has("code")) {
        return CreateButtonDevice(params);
    }
    if (params.Has("hat")) {
        return CreateHatButtonDevice(params);
    }
    if (params.Has("axis_x") && params.Has("axis_y") && params.Has("axis_z")) {
        return CreateMotionDevice(params);
    }
    if (params.Has("motion")) {
        return CreateMotionDevice(params);
    }
    if (params.Has("axis_x") && params.Has("axis_y")) {
        return CreateStickDevice(params);
    }
    if (params.Has("axis")) {
        return CreateAnalogDevice(params);
    }
    LOG_ERROR(Input, "Invalid parameters given");
    return std::make_unique<DummyInput>();
}

OutputFactory::OutputFactory(std::shared_ptr<InputEngine> input_engine_)
    : input_engine(std::move(input_engine_)) {}

std::unique_ptr<Common::Input::OutputDevice> OutputFactory::Create(
    const Common::ParamPackage& params) {
    const PadIdentifier identifier = ParsePadIdentifier(params);

    input_engine->PreSetController(identifier);
    return std::make_unique<OutputFromIdentifier>(identifier, input_engine.get());
}

} // namespace InputCommon
