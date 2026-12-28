#include <Geode/Geode.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <algorithm>
#include <cctype>
#include <cstdlib>

using namespace geode::prelude;

namespace {
    struct Level {
        int id, position;
        bool legacy, twoPlayer;
        std::string name, nlw;
        double enjoyment, gddl;
    };

    struct List {
        std::vector<Level> levels; // sorted hardest first
        int total = 0;
    };

    List s_lists[2]; // classic, platformer
    std::chrono::steady_clock::time_point s_fetched[2];

    bool parse(matjson::Value const& json, List& out) {
        if (!json.isArray()) return false;
        List list;
        for (auto const& item : json) {
            Level l;
            l.id = static_cast<int>(item["level_id"].asInt().unwrapOr(0));
            l.position = static_cast<int>(item["position"].asInt().unwrapOr(0));
            if (l.id <= 0 || l.position <= 0) continue;
            l.legacy = item["status"].asString().unwrapOr("") == "Legacy"
                || item["legacy"].asBool().unwrapOr(false);
            l.twoPlayer = item["two_player"].asBool().unwrapOr(false);
            l.name = item["name"].asString().unwrapOr("?");
            l.nlw = item["nlw_tier"].asString().unwrapOr("-");
            l.enjoyment = item["edel_enjoyment"].asDouble().unwrapOr(-1.0);
            l.gddl = item["gddl_tier"].asDouble().unwrapOr(-1.0);
            if (!l.legacy) list.total = std::max(list.total, l.position);
            list.levels.push_back(l);
        }
        if (list.total == 0) return false;
        std::sort(list.levels.begin(), list.levels.end(), [](Level const& a, Level const& b) {
            return a.position < b.position;
        });
        out = std::move(list);
        return true;
    }

    // loads the list (cached for 15 minutes), then calls done()
    template <class F>
    void withList(async::TaskHolder<web::WebResponse>& holder, int plat, F done) {
        auto age = std::chrono::steady_clock::now() - s_fetched[plat];
        if (s_lists[plat].total > 0 && age < std::chrono::minutes(15)) return done();

        auto req = web::WebRequest();
        req.timeout(asp::Duration::fromSecs(20));
        std::string url = plat
            ? "https://api.aredl.net/v2/api/arepl/levels"
            : "https://api.aredl.net/v2/api/aredl/levels";

        holder.spawn(req.get(url), [plat, done](web::WebResponse res) {
            if (res.ok()) {
                if (auto json = res.json()) {
                    if (parse(json.unwrap(), s_lists[plat])) {
                        s_fetched[plat] = std::chrono::steady_clock::now();
                    }
                }
            }
            done();
        });
    }

    int bestPercent(int id) {
        auto level = GameLevelManager::sharedState()->getSavedLevel(id);
        return level ? level->m_normalPercent.value() : 0;
    }

    std::string rankText(Level const& l, int total) {
        return l.legacy ? std::string("Legacy") : fmt::format("{}/{}", l.position, total);
    }

    std::string lower(std::string s) {
        for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

    std::string describe(Level const& l, int total) {
        auto num = [](double v) { return v < 0 ? std::string("-") : fmt::format("{:.0f}", v); };
        return fmt::format("<cy>{}</c>\nRank: {}\nGDDL tier: {}\nEnjoyment: {}\nNLW: {}\nYour best: {}%",
            l.name, rankText(l, total), num(l.gddl), num(l.enjoyment), l.nlw, bestPercent(l.id));
    }

    CCMenuItemSpriteExtra* makeButton(CCMenu* menu, char const* text, CCPoint pos,
        CCObject* target, SEL_MenuHandler fn, float scale = 0.6f) {
        auto sprite = ButtonSprite::create(text);
        sprite->setScale(scale);
        auto button = CCMenuItemSpriteExtra::create(sprite, target, fn);
        button->setPosition(pos);
        menu->addChild(button);
        return button;
    }
}

class ListPopup : public geode::Popup {
    static constexpr int PER_PAGE = 8;

    async::TaskHolder<web::WebResponse> m_request;
    TextInput* m_search = nullptr;
    CCMenu* m_rowMenu = nullptr;
    CCNode* m_rowText = nullptr;
    CCLabelBMFont* m_status = nullptr;
    std::vector<Level> m_shown;
    std::string m_query;
    Level m_first;
    bool m_hasFirst = false;
    int m_plat = 0, m_filter = 0, m_page = 0;

    bool setup() {
        if (!Popup::init(420.f, 280.f)) return false;
        this->setTitle("AREDL List");

        m_search = TextInput::create(150.f, "Name or rank");
        m_search->setPosition({ 90.f, 236.f });
        m_mainLayer->addChild(m_search);

        auto menu = CCMenu::create();
        menu->setPosition(CCPointZero);
        m_mainLayer->addChild(menu);
        makeButton(menu, "Find", { 190.f, 236.f }, this, menu_selector(ListPopup::onFind));
        makeButton(menu, "Classic/Plat", { 270.f, 236.f }, this, menu_selector(ListPopup::onType), 0.5f);
        makeButton(menu, "Filter", { 355.f, 236.f }, this, menu_selector(ListPopup::onFilter));
        makeButton(menu, "<", { 30.f, 22.f }, this, menu_selector(ListPopup::onPrev));
        makeButton(menu, ">", { 390.f, 22.f }, this, menu_selector(ListPopup::onNext));
        makeButton(menu, "Random", { 95.f, 22.f }, this, menu_selector(ListPopup::onRandom));
        makeButton(menu, "My Stats", { 325.f, 22.f }, this, menu_selector(ListPopup::onStats));

        m_rowText = CCNode::create();
        m_mainLayer->addChild(m_rowText);
        m_rowMenu = CCMenu::create();
        m_rowMenu->setPosition(CCPointZero);
        m_mainLayer->addChild(m_rowMenu);

        m_status = CCLabelBMFont::create("", "goldFont.fnt");
        m_status->setPosition({ 210.f, 22.f });
        m_mainLayer->addChild(m_status);

        this->load();
        return true;
    }

    void load() {
        m_status->setString("Loading...");
        m_status->setScale(0.45f);
        withList(m_request, m_plat, [this] { this->refresh(); });
    }

    void refresh() {
        auto const& list = s_lists[m_plat];
        m_shown.clear();
        for (auto const& l : list.levels) {
            bool beaten = m_filter != 0 && bestPercent(l.id) >= 100;
            if (m_filter == 1 && !beaten) continue;
            if (m_filter == 2 && (beaten || l.legacy)) continue;
            if (!m_query.empty() && lower(l.name).find(m_query) == std::string::npos
                && std::to_string(l.position) != m_query) continue;
            m_shown.push_back(l);
        }

        int pages = std::max(1, (static_cast<int>(m_shown.size()) + PER_PAGE - 1) / PER_PAGE);
        m_page = (m_page + pages) % pages;
        m_rowText->removeAllChildren();
        m_rowMenu->removeAllChildren();

        for (int i = 0; i < PER_PAGE; i++) {
            int index = m_page * PER_PAGE + i;
            if (index >= static_cast<int>(m_shown.size())) break;
            auto const& l = m_shown[index];
            float y = 205.f - i * 22.f;

            auto text = fmt::format("{}  {}", l.legacy ? std::string("Legacy") : fmt::format("#{}", l.position), l.name);
            auto label = CCLabelBMFont::create(text.c_str(), "bigFont.fnt");
            label->setAnchorPoint({ 0.f, 0.5f });
            label->setPosition({ 18.f, y });
            label->limitLabelWidth(280.f, 0.4f, 0.1f);
            if (bestPercent(l.id) >= 100) label->setColor({ 90, 255, 90 });
            m_rowText->addChild(label);

            makeButton(m_rowMenu, "VS", { 335.f, y }, this, menu_selector(ListPopup::onCompare), 0.4f)->setTag(index);
            makeButton(m_rowMenu, "Play", { 385.f, y }, this, menu_selector(ListPopup::onPlay), 0.4f)->setTag(index);
        }

        char const* filters[] = { "All", "Beaten", "Not beaten" };
        auto status = list.total == 0 ? std::string("AREDL unavailable") : fmt::format("{} {} {}/{}",
            m_plat ? "Plat" : "Classic", filters[m_filter], m_page + 1, pages);
        m_status->setString(status.c_str());
        m_status->setScale(0.45f);
    }

    void openLevel(int id) {
        auto search = GJSearchObject::create(SearchType::Search, std::to_string(id));
        auto scene = LevelBrowserLayer::scene(search);
        CCDirector::get()->pushScene(CCTransitionFade::create(0.5f, scene));
    }

    void onFind(CCObject*) {
        m_query = lower(std::string(m_search->getString()));
        m_page = 0;
        this->refresh();
    }
    void onType(CCObject*) {
        m_plat = 1 - m_plat;
        m_page = 0;
        m_hasFirst = false;
        m_rowText->removeAllChildren();
        m_rowMenu->removeAllChildren();
        m_shown.clear();
        this->load();
    }
    void onFilter(CCObject*) {
        m_filter = (m_filter + 1) % 3;
        m_page = 0;
        this->refresh();
    }
    void onPrev(CCObject*) { m_page--; this->refresh(); }
    void onNext(CCObject*) { m_page++; this->refresh(); }
    void onPlay(CCObject* sender) {
        int index = static_cast<CCNode*>(sender)->getTag();
        this->openLevel(m_shown[index].id);
    }
    void onRandom(CCObject*) {
        if (!m_shown.empty()) this->openLevel(m_shown[std::rand() % m_shown.size()].id);
    }

    void onCompare(CCObject* sender) {
        auto picked = m_shown[static_cast<CCNode*>(sender)->getTag()];
        int total = s_lists[m_plat].total;
        if (!m_hasFirst) {
            m_first = picked;
            m_hasFirst = true;
            auto text = fmt::format("{}\nNow press <cg>VS</c> on a second level.", describe(picked, total));
            FLAlertLayer::create("Compare", text, "OK")->show();
            return;
        }
        m_hasFirst = false;
        auto const& harder = m_first.position < picked.position ? m_first : picked;
        auto text = fmt::format("{}\n\n{}\n\n<cr>{}</c> is harder by {} places.",
            describe(m_first, total), describe(picked, total), harder.name,
            std::abs(m_first.position - picked.position));
        FLAlertLayer::create("Versus", text, "OK")->show();
    }

    void onStats(CCObject*) {
        auto const& list = s_lists[m_plat];
        int beaten = 0;
        std::string hardest;
        for (auto const& l : list.levels) { // hardest first
            if (bestPercent(l.id) < 100) continue;
            if (hardest.empty()) hardest = fmt::format("{} ({})", l.name, rankText(l, list.total));
            beaten++;
        }
        auto text = fmt::format("Beaten: <cg>{}</c> of {}\nHardest: <cy>{}</c>",
            beaten, list.levels.size(), hardest.empty() ? std::string("none yet") : hardest);
        FLAlertLayer::create("My Stats", text, "OK")->show();
    }

public:
    static ListPopup* create() {
        auto popup = new ListPopup;
        if (popup->setup()) {
            popup->autorelease();
            return popup;
        }
        delete popup;
        return nullptr;
    }
};

class $modify(AredlMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;
        auto mod = Mod::get();
        if (!mod->getSettingValue<bool>("show-button")) return true;

        auto style = mod->getSettingValue<std::string>("button-color");
        char const* texture = style == "Blue" ? "GJ_button_02.png"
            : style == "Pink" ? "GJ_button_03.png"
            : style == "Gray" ? "GJ_button_04.png" : "GJ_button_01.png";
        auto sprite = ButtonSprite::create("AREDL", 50, true, "bigFont.fnt", texture, 30.f, 0.6f);
        sprite->setScale(static_cast<float>(mod->getSettingValue<double>("button-size")));

        auto corner = mod->getSettingValue<std::string>("button-corner");
        auto size = CCDirector::get()->getWinSize();
        CCPoint pos = {
            corner.find("Left") != std::string::npos ? 45.f : size.width - 45.f,
            corner.find("Top") != std::string::npos ? size.height - 30.f : 80.f
        };
        pos.x += static_cast<float>(mod->getSettingValue<double>("button-x"));
        pos.y += static_cast<float>(mod->getSettingValue<double>("button-y"));

        auto button = CCMenuItemSpriteExtra::create(sprite, this, menu_selector(AredlMenuLayer::onAredl));
        button->setPosition(pos);
        auto menu = CCMenu::create();
        menu->setPosition(CCPointZero);
        menu->setID("aredl-menu"_spr);
        menu->addChild(button);
        this->addChild(menu, 10);
        return true;
    }

    void onAredl(CCObject*) {
        ListPopup::create()->show();
    }
};

class $modify(LevelInfoLayer) {
    struct Fields {
        async::TaskHolder<web::WebResponse> request;
        CCLabelBMFont* label = nullptr;
    };

    bool init(GJGameLevel* level, bool challenge) {
        if (!LevelInfoLayer::init(level, challenge)) return false;
        if (level->m_stars.value() != 10 || level->m_demonDifficulty != 6) return true;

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
        if (m_difficultySprite) pos = m_difficultySprite->getPosition() + CCPoint { 0.f, 34.f };
        pos.x += static_cast<float>(mod->getSettingValue<double>("x-offset"));
        pos.y += static_cast<float>(mod->getSettingValue<double>("y-offset"));
        label->setPosition(pos);
        label->setID("aredl-label"_spr);
        this->addChild(label, 20);
        m_fields->label = label;

        int plat = level->isPlatformer() ? 1 : 0;
        int id = level->m_levelID.value();
        withList(m_fields->request, plat, [this, plat, id] {
            auto const& list = s_lists[plat];
            std::vector<Level> found;
            for (auto const& l : list.levels) {
                if (l.id == id) found.push_back(l);
            }
            std::string text = list.total == 0 ? "AREDL unavailable" : "AREDL";
            if (list.total > 0 && found.empty()) text += "\nNot ranked yet";
            for (auto const& l : found) {
                text += "\n";
                if (found.size() > 1) text += l.twoPlayer ? "2P " : "Solo ";
                text += rankText(l, list.total);
            }
            m_fields->label->setString(text.c_str());
        });
        return true;
    }
};
