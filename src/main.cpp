#include <Geode/Geode.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <algorithm>
#include <chrono>
#include <unordered_map>

using namespace geode::prelude;

namespace {
    struct Entry {
        int position;
        bool legacy;
        bool twoPlayer;
    };

    struct List {
        // one level ID can have two entries: solo and 2P
        std::unordered_map<int, std::vector<Entry>> levels;
        int total = 0; // lowest position on the main list
        std::chrono::steady_clock::time_point fetched;

        bool fresh() const {
            return total > 0 && std::chrono::steady_clock::now() - fetched < std::chrono::minutes(15);
        }
    };

    List s_classic;
    List s_platformer;

    bool parse(matjson::Value const& json, List& out) {
        if (!json.isArray()) return false;
        List list;
        for (auto const& item : json) {
            int id = static_cast<int>(item["level_id"].asInt().unwrapOr(0));
            int pos = static_cast<int>(item["position"].asInt().unwrapOr(0));
            if (id <= 0 || pos <= 0) continue;

            bool legacy = item["status"].asString().unwrapOr("") == "Legacy"
                || item["legacy"].asBool().unwrapOr(false);
            bool twoPlayer = item["two_player"].asBool().unwrapOr(false);

            list.levels[id].push_back({ pos, legacy, twoPlayer });
            if (!legacy) list.total = std::max(list.total, pos);
        }
        if (list.total == 0) return false;
        list.fetched = std::chrono::steady_clock::now();
        out = std::move(list);
        return true;
    }
}

class $modify(AredlInfoLayer, LevelInfoLayer) {
    struct Fields {
        async::TaskHolder<web::WebResponse> request;
        CCLabelBMFont* label = nullptr;
    };

    bool init(GJGameLevel* level, bool challenge) {
        if (!LevelInfoLayer::init(level, challenge)) return false;

        bool extreme = level->m_stars.value() == 10 && level->m_demonDifficulty == 6;
        if (!extreme) return true;

        auto mod = Mod::get();
        auto font = mod->getSettingValue<std::string>("font");
        char const* fontFile = font == "Gold" ? "goldFont.fnt"
            : font == "Chat" ? "chatFont.fnt" : "bigFont.fnt";

        auto label = CCLabelBMFont::create("AREDL ...", fontFile);
        label->setAlignment(kCCTextAlignmentCenter);
        label->setScale(static_cast<float>(mod->getSettingValue<double>("size")));
        label->setColor(mod->getSettingValue<ccColor3B>("color"));
        label->setOpacity(static_cast<GLubyte>(mod->getSettingValue<int64_t>("opacity")));
        label->setAnchorPoint({ 0.5f, 0.f });

        auto size = CCDirector::get()->getWinSize();
        CCPoint pos = { size.width / 2 - 100.f, size.height / 2 + 70.f };
        if (m_difficultySprite) {
            pos = m_difficultySprite->getPosition() + CCPoint { 0.f, 34.f };
        }
        pos.x += static_cast<float>(mod->getSettingValue<double>("x-offset"));
        pos.y += static_cast<float>(mod->getSettingValue<double>("y-offset"));
        label->setPosition(pos);
        label->setID("aredl-label"_spr);
        this->addChild(label, 20);
        m_fields->label = label;

        bool platformer = level->isPlatformer();
        List& list = platformer ? s_platformer : s_classic;

        if (list.fresh()) {
            this->showRank(list);
            return true;
        }

        std::string url = platformer
            ? "https://api.aredl.net/v2/api/arepl/levels"
            : "https://api.aredl.net/v2/api/aredl/levels";

        auto req = web::WebRequest();
        req.timeout(asp::Duration::fromSecs(20));

        // the holder cancels the request if you leave the page
        m_fields->request.spawn(req.get(url), [this, &list](web::WebResponse res) {
            bool ok = false;
            if (res.ok()) {
                if (auto json = res.json()) ok = parse(json.unwrap(), list);
            }
            if (!ok) log::warn("AREDL request failed, code {}", res.code());

            if (list.total > 0) this->showRank(list);
            else m_fields->label->setString("AREDL unavailable");
        });

        return true;
    }

    void showRank(List const& list) {
        auto it = list.levels.find(m_level->m_levelID.value());
        if (it == list.levels.end()) {
            m_fields->label->setString("AREDL\nNot ranked yet");
            return;
        }

        auto entries = it->second;
        std::sort(entries.begin(), entries.end(), [](Entry const& a, Entry const& b) {
            return a.twoPlayer < b.twoPlayer;
        });

        std::string text = "AREDL";
        for (auto const& e : entries) {
            text += "\n";
            if (entries.size() > 1) text += e.twoPlayer ? "2P " : "Solo ";
            if (e.legacy) text += "Legacy";
            else text += fmt::format("{}/{}", e.position, list.total);
        }
        m_fields->label->setString(text.c_str());
    }
};
