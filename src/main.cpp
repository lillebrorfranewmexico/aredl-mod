#include <Geode/Geode.hpp>
#include <Geode/modify/LevelInfoLayer.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/async.hpp>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <set>

using namespace geode::prelude;

namespace {
    struct Level {
        int id, position;
        bool legacy, twoPlayer;
        std::string uuid, name, nlw;
        std::vector<std::string> tags;
        double enjoyment, gddl;
    };

    struct List {
        std::vector<Level> levels; // sorted hardest first
        int total = 0;
    };

    List s_lists[2]; // classic, platformer
    std::chrono::steady_clock::time_point s_fetched[2];

    std::string lower(std::string s) {
        for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    }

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
            l.uuid = item["id"].asString().unwrapOr("");
            l.name = item["name"].asString().unwrapOr("?");
            l.nlw = item["nlw_tier"].asString().unwrapOr("-");
            l.enjoyment = item["edel_enjoyment"].asDouble().unwrapOr(-1.0);
            l.gddl = item["gddl_tier"].asDouble().unwrapOr(-1.0);
            if (item["tags"].isArray()) {
                for (auto const& tag : item["tags"]) {
                    l.tags.push_back(lower(tag.asString().unwrapOr("")));
                }
            }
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

    struct Tag {
        std::string name, category;
        int plat;
    };
    std::map<std::string, Tag> s_tags;
    std::map<std::string, int> s_picked; // 1 = must have, 2 = must not have
    std::set<std::string> s_tried;
    bool s_tagBusy[2] = {};
    int s_tagVersion = 0;

    void loadTags(int plat) {
        static async::TaskHolder<web::WebResponse>* holders[2] = {
            new async::TaskHolder<web::WebResponse>, new async::TaskHolder<web::WebResponse>
        };
        for (auto const& l : s_lists[plat].levels) {
            bool unknown = false;
            for (auto const& id : l.tags) {
                if (!s_tags.count(id) && !s_tried.count(id)) unknown = true;
            }
            if (!unknown) continue;
            for (auto const& id : l.tags) s_tried.insert(id);
            s_tagBusy[plat] = true;

            auto req = web::WebRequest();
            req.timeout(asp::Duration::fromSecs(20));
            auto url = std::string("https://api.aredl.net/v2/api/")
                + (plat ? "arepl" : "aredl") + "/levels/" + l.uuid;
            holders[plat]->spawn(req.get(url), [plat](web::WebResponse res) {
                if (res.ok()) {
                    if (auto result = res.json()) {
                        auto json = result.unwrap();
                        if (json["tags"].isArray()) {
                            for (auto const& t : json["tags"]) {
                                s_tags[lower(t["id"].asString().unwrapOr(""))] = {
                                    t["name"].asString().unwrapOr("?"),
                                    t["category"].asString().unwrapOr("Other"), plat
                                };
                            }
                        }
                    }
                }
                s_tagVersion++;
                Loader::get()->queueInMainThread([plat] { loadTags(plat); });
            });
            return;
        }
        s_tagBusy[plat] = false;
        s_tagVersion++;
    }

    void dance(CCNode* parent, int face, CCPoint pos, float scale, float speed) {
        auto frame = fmt::format("difficulty_{:02}_btn_001.png", face);
        auto sprite = CCSprite::createWithSpriteFrameName(frame.c_str());
        if (!sprite) return;
        sprite->setPosition(pos);
        sprite->setScale(scale);
        sprite->setRotation(-15.f);
        sprite->runAction(CCRepeatForever::create(CCSequence::create(
            CCRotateTo::create(speed, 15.f), CCRotateTo::create(speed, -15.f), nullptr)));
        sprite->runAction(CCRepeatForever::create(CCSequence::create(
            CCMoveBy::create(speed / 2, { 0.f, 6.f }), CCMoveBy::create(speed / 2, { 0.f, -6.f }), nullptr)));
        parent->addChild(sprite, 5);
    }

    int bestPercent(int id) {
        auto level = GameLevelManager::sharedState()->getSavedLevel(id);
        return level ? level->m_normalPercent.value() : 0;
    }

    std::string rankText(Level const& l, int total) {
        return l.legacy ? std::string("Legacy") : fmt::format("{}/{}", l.position, total);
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

class TagPopup : public geode::Popup {
    std::vector<std::string> m_ids;
    std::vector<CCLabelBMFont*> m_labels;

    void paint(int i) {
        int mode = s_picked.count(m_ids[i]) ? s_picked[m_ids[i]] : 0;
        m_labels[i]->setColor(mode == 1 ? ccColor3B{ 80, 255, 80 }
            : mode == 2 ? ccColor3B{ 255, 80, 80 } : ccColor3B{ 255, 255, 255 });
    }

    bool setup(int plat) {
        if (!Popup::init(440.f, 300.f, "GJ_square02.png")) return false;
        this->setTitle(s_tagBusy[plat] ? "Tags (still loading, reopen)" : "Green = has, Red = hide");

        std::map<std::string, std::vector<std::string>> groups;
        for (auto const& [id, tag] : s_tags) {
            if (tag.plat == plat) groups[tag.category].push_back(id);
        }
        int lines = 0;
        for (auto const& [category, ids] : groups) lines += 1 + (static_cast<int>(ids.size()) + 4) / 5;
        float step = std::min(22.f, 240.f / std::max(1, lines));

        auto menu = CCMenu::create();
        menu->setPosition(CCPointZero);
        m_mainLayer->addChild(menu);

        float y = 255.f;
        for (auto const& [category, ids] : groups) {
            auto header = CCLabelBMFont::create(category.c_str(), "goldFont.fnt");
            header->setPosition({ 220.f, y });
            header->setScale(0.55f);
            m_mainLayer->addChild(header);
            y -= step;
            int column = 0;
            for (auto const& id : ids) {
                auto label = CCLabelBMFont::create(s_tags[id].name.c_str(), "bigFont.fnt");
                label->limitLabelWidth(78.f, 0.4f, 0.1f);
                auto button = CCMenuItemSpriteExtra::create(label, this, menu_selector(TagPopup::onTag));
                button->setPosition({ 50.f + column * 85.f, y });
                button->setTag(static_cast<int>(m_ids.size()));
                menu->addChild(button);
                m_ids.push_back(id);
                m_labels.push_back(label);
                this->paint(static_cast<int>(m_ids.size()) - 1);
                if (++column == 5) { column = 0; y -= step; }
            }
            if (column != 0) y -= step;
        }
        return true;
    }

    void onTag(CCObject* sender) {
        int i = static_cast<CCNode*>(sender)->getTag();
        int mode = (s_picked.count(m_ids[i]) ? s_picked[m_ids[i]] : 0);
        mode = (mode + 1) % 3;
        if (mode == 0) s_picked.erase(m_ids[i]);
        else s_picked[m_ids[i]] = mode;
        s_tagVersion++;
        this->paint(i);
    }

public:
    static TagPopup* create(int plat) {
        auto popup = new TagPopup;
        if (popup->setup(plat)) {
            popup->autorelease();
            return popup;
        }
        delete popup;
        return nullptr;
    }
};

class ListPopup : public geode::Popup {
    static constexpr int PER_PAGE = 5;

    async::TaskHolder<web::WebResponse> m_request;
    TextInput* m_search = nullptr;
    TextInput* m_from = nullptr;
    TextInput* m_to = nullptr;
    CCMenu* m_rowMenu = nullptr;
    CCNode* m_rows = nullptr;
    CCLabelBMFont* m_status = nullptr;
    CCLabelBMFont* m_summary = nullptr;
    std::vector<Level> m_shown;
    std::string m_query;
    Level m_first;
    bool m_hasFirst = false;
    int m_plat = 0, m_filter = 0, m_page = 0, m_sort = 0, m_min = 0, m_max = 0, m_seen = 0;

    static constexpr char const* FILTERS[3] = { "All", "Beaten", "Not beaten" };
    static constexpr char const* SORTS[3] = { "Hardest", "Most enjoyed", "GDDL tier" };

    TextInput* input(float width, char const* hint, float x) {
        auto box = TextInput::create(width, hint);
        box->setPosition({ x, 250.f });
        box->setScale(0.8f);
        m_mainLayer->addChild(box);
        return box;
    }

    CCLabelBMFont* text(std::string const& value, char const* font, CCPoint pos, float width, float scale, CCNode* parent) {
        auto label = CCLabelBMFont::create(value.c_str(), font);
        label->setPosition(pos);
        label->limitLabelWidth(width, scale, 0.1f);
        parent->addChild(label);
        return label;
    }

    bool setup() {
        if (!Popup::init(440.f, 300.f, "GJ_square02.png")) return false;
        this->setTitle("AREDL List");

        m_search = input(150.f, "Name", 75.f);
        m_from = input(75.f, "Rank", 183.f);
        m_to = input(75.f, "To", 249.f);

        auto menu = CCMenu::create();
        menu->setPosition(CCPointZero);
        m_mainLayer->addChild(menu);
        makeButton(menu, "Search", { 318.f, 250.f }, this, menu_selector(ListPopup::onFind), 0.55f);
        makeButton(menu, "Refresh", { 394.f, 250.f }, this, menu_selector(ListPopup::onRefresh), 0.55f);
        makeButton(menu, "Classic/Plat", { 62.f, 220.f }, this, menu_selector(ListPopup::onType), 0.5f);
        makeButton(menu, "Status", { 160.f, 220.f }, this, menu_selector(ListPopup::onFilter), 0.5f);
        makeButton(menu, "Tags", { 235.f, 220.f }, this, menu_selector(ListPopup::onTags), 0.5f);
        makeButton(menu, "Sort", { 305.f, 220.f }, this, menu_selector(ListPopup::onSort), 0.5f);
        makeButton(menu, "Clear", { 375.f, 220.f }, this, menu_selector(ListPopup::onClear), 0.5f);
        makeButton(menu, "<", { 25.f, 20.f }, this, menu_selector(ListPopup::onPrev), 0.6f);
        makeButton(menu, "Random", { 95.f, 20.f }, this, menu_selector(ListPopup::onRandom), 0.55f);
        makeButton(menu, "My Stats", { 345.f, 20.f }, this, menu_selector(ListPopup::onStats), 0.55f);
        makeButton(menu, ">", { 415.f, 20.f }, this, menu_selector(ListPopup::onNext), 0.6f);

        m_summary = text("", "bigFont.fnt", { 220.f, 198.f }, 400.f, 0.35f, m_mainLayer);
        m_status = text("", "goldFont.fnt", { 220.f, 20.f }, 150.f, 0.5f, m_mainLayer);
        m_rows = CCNode::create();
        m_mainLayer->addChild(m_rows);
        m_rowMenu = CCMenu::create();
        m_rowMenu->setPosition(CCPointZero);
        m_mainLayer->addChild(m_rowMenu);

        for (int i = 0; i < 5; i++) {
            float y = 45.f + i * 52.f;
            dance(m_mainLayer, i + 1, { -28.f, y }, 0.8f, 0.3f + i * 0.05f);
            dance(m_mainLayer, i + 6, { 468.f, y }, 0.65f, 0.5f - i * 0.05f);
        }
        this->schedule(schedule_selector(ListPopup::onTick), 0.3f);

        this->load();
        return true;
    }

    void load() {
        m_status->setString("Loading...");
        withList(m_request, m_plat, [this] {
            if (!s_tagBusy[m_plat]) loadTags(m_plat);
            this->refresh();
        });
    }

    bool matches(Level const& l) {
        if (m_filter != 0) {
            bool beaten = bestPercent(l.id) >= 100;
            if (m_filter == 1 && !beaten) return false;
            if (m_filter == 2 && beaten) return false;
        }
        if ((m_min > 0 || m_max > 0) && l.legacy) return false;
        if (m_min > 0 && l.position < m_min) return false;
        if (m_max > 0 && l.position > m_max) return false;
        if (!m_query.empty() && lower(l.name).find(m_query) == std::string::npos) return false;
        for (auto const& [id, mode] : s_picked) {
            if (s_tags[id].plat != m_plat) continue;
            bool has = std::find(l.tags.begin(), l.tags.end(), id) != l.tags.end();
            if ((mode == 1 && !has) || (mode == 2 && has)) return false;
        }
        return true;
    }

    void clearRows() {
        m_shown.clear();
        m_rows->removeAllChildren();
        m_rowMenu->removeAllChildren();
    }

    void refresh() {
        auto const& list = s_lists[m_plat];
        this->clearRows();
        for (auto const& l : list.levels) {
            if (this->matches(l)) m_shown.push_back(l);
        }
        if (m_sort != 0) {
            std::stable_sort(m_shown.begin(), m_shown.end(), [this](Level const& a, Level const& b) {
                return m_sort == 1 ? a.enjoyment > b.enjoyment : a.gddl > b.gddl;
            });
        }
        int count = static_cast<int>(m_shown.size());
        int pages = std::max(1, (count + PER_PAGE - 1) / PER_PAGE);
        m_page = (m_page + pages) % pages;

        for (int i = 0; i < PER_PAGE && m_page * PER_PAGE + i < count; i++) {
            int index = m_page * PER_PAGE + i;
            auto const& l = m_shown[index];
            float y = 172.f - i * 31.f;
            bool beaten = bestPercent(l.id) >= 100;

            // color by rank band
            ccColor4B color = l.legacy ? ccc4(90, 90, 90, 210)
                : l.position <= 75 ? ccc4(190, 30, 40, 210)
                : l.position <= 150 ? ccc4(210, 100, 20, 210)
                : l.position <= 500 ? ccc4(120, 40, 170, 210)
                : l.position <= 1000 ? ccc4(30, 80, 180, 210)
                : ccc4(20, 130, 120, 210);
            auto card = CCLayerColor::create(color, 420.f, 29.f);
            card->setPosition({ 10.f, y - 14.5f });
            m_rows->addChild(card);

            dance(m_rows, 10, { 27.f, y - 3.f }, 0.42f, 0.3f + i * 0.04f);

            auto rank = l.legacy ? std::string("Legacy") : fmt::format("#{}", l.position);
            auto name = this->text(fmt::format("{}  {}", rank, l.name), "bigFont.fnt",
                { 45.f, y + 6.f }, 290.f, 0.45f, m_rows);
            name->setAnchorPoint({ 0.f, 0.5f });
            if (beaten) name->setColor({ 120, 255, 120 });

            std::string info = beaten ? "BEATEN" : fmt::format("Best {}%", bestPercent(l.id));
            for (auto const& id : l.tags) {
                if (s_tags.count(id)) info += " | " + s_tags[id].name;
            }
            auto sub = this->text(info, "chatFont.fnt", { 45.f, y - 7.f }, 290.f, 0.5f, m_rows);
            sub->setAnchorPoint({ 0.f, 0.5f });
            sub->setColor({ 255, 230, 120 });

            makeButton(m_rowMenu, "VS", { 365.f, y }, this, menu_selector(ListPopup::onCompare), 0.45f)->setTag(index);
            makeButton(m_rowMenu, "Play", { 405.f, y }, this, menu_selector(ListPopup::onPlay), 0.45f)->setTag(index);
        }

        auto range = m_min > 0 || m_max > 0
            ? fmt::format("Rank {}-{}", std::max(1, m_min), m_max > 0 ? m_max : list.total)
            : std::string("All ranks");
        std::string picked;
        for (auto const& [id, mode] : s_picked) {
            if (s_tags[id].plat == m_plat) picked += (mode == 1 ? " +" : " -") + s_tags[id].name;
        }
        auto summary = fmt::format("{} | {} | {} | {} |{}", m_plat ? "Platformer" : "Classic",
            FILTERS[m_filter], SORTS[m_sort], range, picked.empty() ? std::string(" All tags") : picked);
        m_summary->setString(summary.c_str());
        m_summary->limitLabelWidth(400.f, 0.35f, 0.1f);

        auto status = list.total == 0 ? std::string("AREDL unavailable")
            : fmt::format("{} levels  {}/{}", count, m_page + 1, pages);
        m_status->setString(status.c_str());
        m_status->limitLabelWidth(150.f, 0.5f, 0.1f);
    }

    void openLevel(int id) {
        auto search = GJSearchObject::create(SearchType::Search, std::to_string(id));
        auto scene = LevelBrowserLayer::scene(search);
        CCDirector::get()->pushScene(CCTransitionFade::create(0.5f, scene));
    }

    void changed() {
        m_page = 0;
        this->refresh();
    }

    void onFind(CCObject*) {
        m_query = lower(std::string(m_search->getString()));
        m_min = std::atoi(std::string(m_from->getString()).c_str());
        m_max = std::atoi(std::string(m_to->getString()).c_str());
        this->changed();
    }
    void onTags(CCObject*) { TagPopup::create(m_plat)->show(); }
    void onSort(CCObject*) { m_sort = (m_sort + 1) % 3; this->changed(); }
    void onTick(float) {
        if (m_seen == s_tagVersion || s_lists[m_plat].total == 0) return;
        m_seen = s_tagVersion;
        this->refresh();
    }
    void onClear(CCObject*) {
        m_search->setString("");
        m_from->setString("");
        m_to->setString("");
        m_query.clear();
        s_picked.clear();
        m_min = m_max = m_filter = m_sort = 0;
        this->changed();
    }
    void onRefresh(CCObject*) {
        s_fetched[m_plat] = {};
        s_tried.clear();
        this->clearRows();
        this->load();
    }
    void onType(CCObject*) {
        m_plat = 1 - m_plat;
        m_page = 0;
        m_hasFirst = false;
        this->clearRows();
        this->load();
    }
    void onFilter(CCObject*) { m_filter = (m_filter + 1) % 3; this->changed(); }
    void onPrev(CCObject*) { m_page--; this->refresh(); }
    void onNext(CCObject*) { m_page++; this->refresh(); }
    void onPlay(CCObject* sender) {
        this->openLevel(m_shown[static_cast<CCNode*>(sender)->getTag()].id);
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
