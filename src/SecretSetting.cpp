#include "SecretSetting.hpp"

#include <Geode/loader/Mod.hpp>
#include <Geode/utils/JsonValidation.hpp>
#include <Geode/utils/cocos.hpp>

using namespace geode::prelude;

namespace liveychat {
    namespace {
        class SecretStringSettingNodeV3 final : public SettingValueNodeV3<SecretStringSettingV3> {
        protected:
            bool init(std::shared_ptr<SecretStringSettingV3> setting, float width) {
                if (!SettingValueNodeV3::init(setting, width)) return false;

                m_input = TextInput::create(width / 2.0f, "Text");
                m_input->setID("secret-string-setting-input");
                m_input->setCallback([this](std::string const& value) {
                    this->setValue(SecretString{value}, m_input);
                });
                m_input->setScale(0.7f);
                m_input->setString(this->getSetting()->getValue().value);
                m_input->setPasswordMode(true);
                if (auto filter = this->getSetting()->getAllowedCharacters()) {
                    m_input->setFilter(*filter);
                }

                this->getButtonMenu()->addChildAtPosition(m_input, Anchor::Center);
                this->updateState(nullptr);
                return true;
            }

            void updateState(CCNode* invoker) override {
                SettingValueNodeV3::updateState(invoker);
                if (invoker != m_input) {
                    m_input->setString(this->getValue().value);
                }
                m_input->setEnabled(this->getSetting()->shouldEnable());
            }

        public:
            static SecretStringSettingNodeV3* create(
                std::shared_ptr<SecretStringSettingV3> setting, float width) {
                auto* ret = new SecretStringSettingNodeV3();
                if (ret->init(std::move(setting), width)) {
                    ret->autorelease();
                    return ret;
                }
                delete ret;
                return nullptr;
            }

        private:
            TextInput* m_input = nullptr;
        };
    }

    Result<std::shared_ptr<SettingV3>> SecretStringSettingV3::parse(
        std::string key, std::string modID, matjson::Value const& json) {
        auto ret = std::make_shared<SecretStringSettingV3>();
        auto root = checkJson(json, "SecretStringSettingV3");
        ret->parseBaseProperties(std::move(key), std::move(modID), root);
        root.has("filter").into(ret->m_filter);
        root.checkUnknownKeys();
        return root.ok(ret);
    }

    Result<> SecretStringSettingV3::isValid(SecretString value) const {
        if (m_filter) {
            for (char c : value.value) {
                if (m_filter->find(c) == std::string::npos) {
                    return Err("Character '{}' is not allowed in this setting", c);
                }
            }
        }
        return Ok();
    }

    std::optional<std::string> SecretStringSettingV3::getAllowedCharacters() const {
        return m_filter;
    }

    SettingNodeV3* SecretStringSettingV3::createNode(float width) {
        return SecretStringSettingNodeV3::create(
            std::static_pointer_cast<SecretStringSettingV3>(shared_from_this()), width);
    }

    Result<> registerSecretSettingType() {
        return Mod::get()->registerCustomSettingType(
            "secret-string", &SecretStringSettingV3::parse);
    }
}
