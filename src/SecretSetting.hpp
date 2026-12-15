#pragma once

#include <Geode/loader/SettingV3.hpp>
#include <Geode/ui/TextInput.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace liveychat {
    // Custom settings cannot use std::string directly: that type is already
    // mapped to Geode's built-in string setting. This wrapper keeps the value
    // a plain JSON string while giving the setting its own type.
    struct SecretString {
        std::string value;

        SecretString() = default;
        SecretString(std::string_view value) : value(value) {}
        SecretString(std::string value) : value(std::move(value)) {}

        bool operator==(SecretString const&) const = default;
    };
}

template <>
struct matjson::Serialize<liveychat::SecretString> {
    static matjson::Value toJson(liveychat::SecretString const& value) {
        return value.value;
    }

    static geode::Result<liveychat::SecretString> fromJson(matjson::Value const& json) {
        GEODE_UNWRAP_INTO(auto value, json.as<std::string>());
        return geode::Ok(liveychat::SecretString(std::move(value)));
    }
};

namespace liveychat {
    class SecretStringSettingV3 : public geode::SettingBaseValueV3<SecretString> {
    public:
        static geode::Result<std::shared_ptr<geode::SettingV3>> parse(
            std::string key,
            std::string modID,
            matjson::Value const& json);

        geode::Result<> isValid(SecretString value) const override;
        std::optional<std::string> getAllowedCharacters() const;

        geode::SettingNodeV3* createNode(float width) override;

    private:
        std::optional<std::string> m_filter;
    };
}

namespace geode {
    template <>
    struct SettingTypeForValueType<liveychat::SecretString> {
        using SettingType = liveychat::SecretStringSettingV3;
    };
}

namespace liveychat {
    // Custom types must be registered before the mod's settings are read.
    geode::Result<> registerSecretSettingType();
}
