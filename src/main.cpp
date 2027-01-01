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
#include <cmath>
#include <ctime>
#include <sstream>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/ui/Notification.hpp>
#include <Geode/ui/LazySprite.hpp>
#include <random>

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

    bool isFavorite(int id);
    bool toggleFavorite(int id, std::string const& name);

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

        auto file = Mod::get()->getSaveDir() / fmt::format("aredl-{}.json", plat);
        holder.spawn(req.get(url), [plat, done, file](web::WebResponse res) {
            if (res.ok()) {
                if (auto json = res.json()) {
                    if (parse(json.unwrap(), s_lists[plat])) {
                        s_fetched[plat] = std::chrono::steady_clock::now();
                        if (auto body = res.string()) {
                            auto written = geode::utils::file::writeString(file, body.unwrap());
                            (void)written;
                        }
                    }
                }
            }
            // website down or no internet: use the saved copy
            if (s_lists[plat].total == 0) {
                if (auto text = geode::utils::file::readString(file)) {
                    if (auto json = matjson::parse(text.unwrap())) parse(json.unwrap(), s_lists[plat]);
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

    int coins() { return Mod::get()->getSavedValue<int>("coins", 500); }
    void addCoins(int amount) { Mod::get()->setSavedValue("coins", coins() + amount); }

    constexpr int RANGES[6] = { 25, 50, 100, 200, 500, 0 };
    int rangeIndex() { return Mod::get()->getSavedValue<int>("range", 2) % 6; }

    // dark panel, christmas lights and falling snow
    void decorate(CCNode* layer) {
        auto panel = CCLayerColor::create(ccc4(8, 45, 25, 240), 428.f, 288.f);
        panel->setPosition({ 6.f, 6.f });
        layer->addChild(panel);
        ccColor3B colors[4] = { { 235, 60, 60 }, { 250, 220, 70 }, { 60, 230, 110 }, { 100, 210, 255 } };
        for (int i = 0; i < 16; i++) {
            auto light = CCLabelBMFont::create(".", "bigFont.fnt");
            light->setPosition({ 25.f + i * 26.f, 24.f });
            light->setScale(1.3f);
            light->setColor(colors[i % 4]);
            light->runAction(CCRepeatForever::create(CCSequence::create(
                CCFadeTo::create(0.4f + (i % 3) * 0.2f, 90), CCFadeTo::create(0.4f, 255), nullptr)));
            layer->addChild(light, 6);
        }
        for (int i = 0; i < 22; i++) {
            auto flake = CCLabelBMFont::create(".", "chatFont.fnt");
            float y = 20.f + (i * 67) % 270;
            flake->setPosition({ 15.f + (i * 97) % 410, y });
            flake->setScale(1.f + (i % 3) * 0.4f);
            flake->setOpacity(150);
            float speed = 25.f + (i % 4) * 8.f;
            flake->runAction(CCRepeatForever::create(CCSequence::create(
                CCMoveBy::create(y / speed, { 0.f, -y }), CCMoveBy::create(0.f, { 0.f, 290.f }),
                CCMoveBy::create((290.f - y) / speed, { 0.f, y - 290.f }), nullptr)));
            layer->addChild(flake, 6);
        }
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

static void openLevelById(int id) {
    auto search = GJSearchObject::create(SearchType::Search, std::to_string(id));
    auto scene = LevelBrowserLayer::scene(search);
    CCDirector::get()->pushScene(CCTransitionFade::create(0.5f, scene));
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
        if (!Popup::init(440.f, 300.f, "GJ_square05.png")) return false;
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

class GachaPopup : public geode::Popup {
    struct Pull {
        Level level;
        bool fresh, holo;
    };

    async::TaskHolder<web::WebResponse> m_request;
    CCNode* m_stage = nullptr;
    CCMenu* m_cards = nullptr;
    CCNode* m_bar = nullptr;
    CCLabelBMFont* m_info = nullptr;
    CCLabelBMFont* m_summary = nullptr;
    std::vector<Pull> m_pulled;
    std::mt19937 m_rng{ std::random_device{}() };
    bool m_busy = false;
    int m_album = 0;
    std::string m_line;

    static int rarity(int position) {
        return position <= 25 ? 4 : position <= 100 ? 3 : position <= 300 ? 2 : position <= 700 ? 1 : 0;
    }
    static constexpr char const* NAMES[5] = { "COMMON", "RARE", "EPIC", "LEGENDARY", "MYTHIC" };
    static ccColor4B colorOf(int tier) {
        ccColor4B colors[5] = { ccc4(105, 115, 130, 255), ccc4(30, 110, 220, 255),
            ccc4(140, 50, 200, 255), ccc4(235, 150, 20, 255), ccc4(220, 30, 60, 255) };
        return colors[tier];
    }

    static int saved(char const* key, int fallback) { return Mod::get()->getSavedValue<int>(key, fallback); }
    static bool has(char const* key, int id) {
        auto list = Mod::get()->getSavedValue<std::string>(key, std::string(","));
        return list.find(fmt::format(",{},", id)) != std::string::npos;
    }
    static void add(char const* key, int id) {
        if (has(key, id)) return;
        auto list = Mod::get()->getSavedValue<std::string>(key, std::string(","));
        Mod::get()->setSavedValue(key, list + fmt::format("{},", id));
    }

    // one free pack every 10 minutes, up to 10
    static int packs() {
        int now = static_cast<int>(std::time(nullptr));
        int count = saved("packs", 5);
        int since = saved("pack-time", now);
        int gained = std::max(0, (now - since) / 600);
        count = std::min(10, count + gained);
        since = count >= 10 ? now : since + gained * 600;
        Mod::get()->setSavedValue("packs", count);
        Mod::get()->setSavedValue("pack-time", since);
        return count;
    }

    static void text(CCNode* parent, std::string const& value, char const* font, CCPoint pos, float width, float scale) {
        auto label = CCLabelBMFont::create(value.c_str(), font);
        label->setPosition(pos);
        label->limitLabelWidth(width, scale, 0.1f);
        parent->addChild(label, 3);
    }

    static void box(CCNode* parent, ccColor4B color, float x, float y, float w, float h) {
        auto layer = CCLayerColor::create(color, w, h);
        layer->setPosition({ x, y });
        parent->addChild(layer);
    }

    void status() {
        int count = packs();
        int minutes = std::max(1, 10 - (static_cast<int>(std::time(nullptr)) - saved("pack-time", 0)) / 60);
        auto next = count >= 10 ? std::string("storage full") : fmt::format("next in {} min", minutes);
        auto line = fmt::format("Free packs: {}/10 ({})   Coins: {}", count, next, coins());
        m_info->setString(line.c_str());
        m_info->limitLabelWidth(400.f, 0.55f, 0.1f);
    }

    void progress() {
        m_bar->removeAllChildren();
        int owned[5] = {}, total[5] = {}, all = 0;
        for (auto const& l : s_lists[0].levels) {
            if (l.legacy || l.twoPlayer) continue;
            int tier = rarity(l.position);
            total[tier]++;
            all++;
            if (has("owned", l.id)) owned[tier]++;
        }
        if (!all) return;
        box(m_bar, ccc4(0, 0, 0, 150), 20.f, 60.f, 400.f, 8.f);
        float x = 20.f;
        for (int i = 0; i < 5; i++) {
            float width = 400.f * owned[i] / all;
            if (width > 0) box(m_bar, colorOf(i), x, 60.f, width, 8.f);
            x += width;
            auto color = colorOf(i);
            auto label = CCLabelBMFont::create(fmt::format("{} {}/{}", NAMES[i], owned[i], total[i]).c_str(), "bigFont.fnt");
            label->setPosition({ 60.f + i * 80.f, 77.f });
            label->limitLabelWidth(76.f, 0.3f, 0.1f);
            label->setColor({ color.r, color.g, color.b });
            m_bar->addChild(label);
        }
    }

    CCNode* packNode(float x, float angle) {
        auto node = CCNode::create();
        node->setPosition({ x, 0.f });
        node->setRotation(angle);
        box(node, ccc4(255, 215, 90, 255), -42.f, -61.f, 84.f, 122.f);
        box(node, ccc4(105, 35, 165, 255), -39.f, -58.f, 78.f, 116.f);
        box(node, ccc4(190, 90, 220, 255), -39.f, 34.f, 78.f, 10.f);
        return node;
    }

    void flipSound() { FMODAudioEngine::sharedEngine()->playEffect("gold02.ogg"); }

    static CCNode* rays(ccColor4B color) {
        auto node = CCNode::create();
        color.a = 70;
        for (int i = 0; i < 12; i++) {
            auto arm = CCNode::create();
            arm->setRotation(i * 30.f);
            box(arm, color, -6.f, 0.f, 12.f, 135.f);
            node->addChild(arm);
        }
        node->runAction(CCRepeatForever::create(CCRotateBy::create(8.f, 360.f)));
        return node;
    }

    void idle() {
        m_stage->removeAllChildren();
        m_cards->removeAllChildren();
        m_stage->addChild(rays(ccc4(180, 90, 255, 255)), -1);
        for (int i = -3; i < 0; i++) m_stage->addChild(packNode(i * 14.f, i * 7.f));
        for (int i = 3; i > 0; i--) m_stage->addChild(packNode(i * 14.f, i * 7.f));
        auto front = packNode(0.f, 0.f);
        dance(front, 10, { 0.f, 10.f }, 0.8f, 0.6f);
        text(front, "DEMON PACK", "goldFont.fnt", { 0.f, -28.f }, 70.f, 0.6f);
        text(front, "5 CARDS", "bigFont.fnt", { 0.f, -45.f }, 60.f, 0.4f);
        front->runAction(CCRepeatForever::create(CCSequence::create(
            CCMoveBy::create(0.8f, { 0.f, 7.f }), CCMoveBy::create(0.8f, { 0.f, -7.f }), nullptr)));
        m_stage->addChild(front, 2);
    }

    void showCards(std::vector<Pull> const& pulls) {
        m_stage->removeAllChildren();
        m_cards->removeAllChildren();
        for (int i = 0; i < 5 && i < static_cast<int>(pulls.size()); i++) {
            auto const& p = pulls[i];
            int tier = rarity(p.level.position);
            auto card = CCNode::create();
            card->setContentSize({ 76.f, 112.f });
            box(card, p.holo ? ccc4(255, 255, 255, 255) : ccc4(10, 10, 20, 255), 0.f, 0.f, 76.f, 112.f);
            auto face = CCLayerColor::create(colorOf(tier), 70.f, 106.f);
            face->setPosition({ 3.f, 3.f });
            if (p.holo) {
                face->runAction(CCRepeatForever::create(CCSequence::create(
                    CCTintTo::create(0.5f, 255, 90, 200), CCTintTo::create(0.5f, 80, 220, 255),
                    CCTintTo::create(0.5f, 130, 255, 120), nullptr)));
            }
            card->addChild(face);
            text(card, fmt::format("#{}", p.level.position), "goldFont.fnt", { 38.f, 99.f }, 64.f, 0.55f);
            dance(card, 10, { 38.f, 70.f }, 0.65f, 0.4f + i * 0.05f);
            // the face stays underneath if there is no picture
            auto thumb = LazySprite::create({ 68.f, 38.f }, false);
            thumb->setAutoResize(true);
            thumb->setPosition({ 38.f, 70.f });
            thumb->loadFromUrl(fmt::format("https://levelthumbs.prevter.me/thumbnail/{}/small", p.level.id));
            card->addChild(thumb, 8);
            this->runAction(CCSequence::create(CCDelayTime::create(i * 0.18f),
                CCCallFunc::create(this, callfunc_selector(GachaPopup::flipSound)), nullptr));
            text(card, p.level.name, "bigFont.fnt", { 38.f, 40.f }, 66.f, 0.4f);
            text(card, NAMES[tier], "bigFont.fnt", { 38.f, 24.f }, 62.f, 0.3f);
            auto badge = p.fresh ? std::string(p.holo ? "NEW HOLO" : "NEW") : std::string(p.holo ? "HOLO" : "");
            if (!badge.empty()) text(card, badge, "goldFont.fnt", { 38.f, 9.f }, 64.f, 0.5f);

            auto button = CCMenuItemSpriteExtra::create(card, this, menu_selector(GachaPopup::onCard));
            button->setPosition({ 60.f + i * 80.f, 155.f });
            button->setTag(p.level.id);
            m_cards->addChild(button);
            card->setScaleX(0.f);
            card->runAction(CCSequence::create(CCDelayTime::create(i * 0.18f), CCScaleTo::create(0.2f, 1.f, 1.f), nullptr));
        }
    }

    Pull pullCard() {
        int roll = static_cast<int>(m_rng() % 1000);
        int want = roll < 5 ? 4 : roll < 30 ? 3 : roll < 110 ? 2 : roll < 350 ? 1 : 0;
        std::vector<Level> options;
        for (auto const& l : s_lists[0].levels) {
            if (!l.legacy && !l.twoPlayer && rarity(l.position) == want) options.push_back(l);
        }
        Pull pull{ options[m_rng() % options.size()], false, m_rng() % 12 == 0 };
        pull.fresh = !has("owned", pull.level.id);
        add("owned", pull.level.id);
        if (pull.holo) add("holo", pull.level.id);
        if (!pull.fresh) addCoins(5);
        return pull;
    }

    void open(int amount) {
        if (m_busy || s_lists[0].total < 1000) return;
        int free = packs();
        if (free > 0) {
            amount = std::min(amount, free);
            Mod::get()->setSavedValue("packs", free - amount);
        }
        else if (coins() >= 100) {
            amount = 1;
            addCoins(-100);
        }
        else {
            FLAlertLayer::create("No packs", "Wait for a free pack, or win games to earn coins.", "OK")->show();
            return;
        }
        m_pulled.clear();
        int fresh = 0, holo = 0;
        for (int i = 0; i < amount * 5; i++) {
            m_pulled.push_back(this->pullCard());
            fresh += m_pulled.back().fresh;
            holo += m_pulled.back().holo;
        }
        // best five go on screen
        std::stable_sort(m_pulled.begin(), m_pulled.end(), [](Pull const& a, Pull const& b) {
            return a.level.position < b.level.position;
        });
        auto line = fmt::format("{} packs: {} new, {} holo. Best 5 shown, tap to play", amount, fresh, holo);
        m_busy = true;
        FMODAudioEngine::sharedEngine()->playEffect("playSound_01.ogg");
        this->idle();
        m_summary->setString("Opening...");
        m_line = line;
        this->status();
        for (int i = 0; i < 8; i++) {
            m_stage->runAction(CCSequence::create(CCDelayTime::create(i * 0.1f),
                CCMoveBy::create(0.05f, { i % 2 ? 9.f : -9.f, 0.f }), nullptr));
        }
        this->runAction(CCSequence::create(CCDelayTime::create(1.f),
            CCCallFunc::create(this, callfunc_selector(GachaPopup::reveal)), nullptr));
    }

    void reveal() {
        m_busy = false;
        m_stage->setPosition({ 220.f, 155.f });
        this->showCards(m_pulled);
        int best = rarity(m_pulled.front().level.position);
        m_stage->addChild(rays(colorOf(best)), -1);
        FMODAudioEngine::sharedEngine()->playEffect(best >= 3 ? "achievement_01.ogg" : "chestOpen01.ogg");
        for (int i = 0; i < 12 + best * 10; i++) {
            auto star = CCSprite::createWithSpriteFrameName("GJ_bigStar_001.png");
            if (!star) break;
            float angle = i * 2.4f;
            star->setScale(0.2f + (i % 3) * 0.1f);
            star->runAction(CCMoveBy::create(0.9f, { std::cos(angle) * 210.f, std::sin(angle) * 130.f }));
            star->runAction(CCRotateBy::create(0.9f, 360.f));
            star->runAction(CCFadeOut::create(1.2f));
            m_stage->addChild(star, 8);
        }
        m_summary->setString(m_line.c_str());
        m_summary->limitLabelWidth(400.f, 0.5f, 0.1f);
        auto flash = CCLayerColor::create(ccc4(255, 255, 255, 210), 428.f, 180.f);
        flash->setPosition({ -214.f, -90.f });
        flash->runAction(CCFadeOut::create(0.4f));
        m_stage->addChild(flash, 9);
        this->progress();
        this->status();
    }

    void album(int step) {
        if (m_busy) return;
        std::vector<Pull> mine;
        for (auto const& l : s_lists[0].levels) {
            if (!l.legacy && !l.twoPlayer && has("owned", l.id)) mine.push_back({ l, false, has("holo", l.id) });
        }
        if (mine.empty()) return m_summary->setString("Open a pack first");
        int pages = (static_cast<int>(mine.size()) + 4) / 5;
        m_album = (m_album + step + pages) % pages;
        auto first = mine.begin() + m_album * 5;
        auto last = mine.begin() + std::min<int>(mine.size(), m_album * 5 + 5);
        this->showCards(std::vector<Pull>(first, last));
        auto line = fmt::format("Your album: page {}/{}", m_album + 1, pages);
        m_summary->setString(line.c_str());
        m_summary->limitLabelWidth(400.f, 0.5f, 0.1f);
    }

    bool setup() {
        if (!Popup::init(440.f, 300.f, "GJ_square05.png")) return false;
        decorate(m_mainLayer);
        m_buttonMenu->setZOrder(20);
        this->setTitle("Demon Packs");

        auto label = [this](char const* font, float y) {
            auto l = CCLabelBMFont::create("", font);
            l->setPosition({ 220.f, y });
            m_mainLayer->addChild(l, 8);
            return l;
        };
        m_info = label("goldFont.fnt", 250.f);
        m_summary = label("bigFont.fnt", 229.f);

        m_bar = CCNode::create();
        m_mainLayer->addChild(m_bar, 2);
        m_stage = CCNode::create();
        m_stage->setPosition({ 220.f, 155.f });
        m_mainLayer->addChild(m_stage, 3);
        m_cards = CCMenu::create();
        m_cards->setPosition(CCPointZero);
        m_mainLayer->addChild(m_cards, 4);

        auto menu = CCMenu::create();
        menu->setPosition(CCPointZero);
        m_mainLayer->addChild(menu, 8);
        makeButton(menu, "Open pack", { 95.f, 36.f }, this, menu_selector(GachaPopup::onOne), 0.65f);
        makeButton(menu, "Open all", { 205.f, 36.f }, this, menu_selector(GachaPopup::onAll), 0.65f);
        makeButton(menu, "<", { 285.f, 36.f }, this, menu_selector(GachaPopup::onPrev));
        makeButton(menu, "Album", { 345.f, 36.f }, this, menu_selector(GachaPopup::onAlbum));
        makeButton(menu, ">", { 405.f, 36.f }, this, menu_selector(GachaPopup::onNext));

        this->idle();
        this->status();
        withList(m_request, 0, [this] { this->progress(); });
        return true;
    }

    void onOne(CCObject*) { this->open(1); }
    void onAll(CCObject*) { this->open(10); }
    void onAlbum(CCObject*) { m_album = 0; this->album(0); }
    void onPrev(CCObject*) { this->album(-1); }
    void onNext(CCObject*) { this->album(1); }
    void onCard(CCObject* sender) { openLevelById(static_cast<CCNode*>(sender)->getTag()); }

public:
    static GachaPopup* create() {
        auto popup = new GachaPopup;
        if (popup->setup()) {
            popup->autorelease();
            return popup;
        }
        delete popup;
        return nullptr;
    }
};

class GamesPopup : public geode::Popup {
    struct Slot {
        CCMenuItemSpriteExtra* button;
        CCLabelBMFont* label;
        float width;
    };

    async::TaskHolder<web::WebResponse> m_request;
    std::vector<Slot> m_slots; // 0-3 answers, 4-6 actions
    CCLabelBMFont* m_head = nullptr;
    CCLabelBMFont* m_sub = nullptr;
    CCLabelBMFont* m_info = nullptr;
    TextInput* m_input = nullptr;
    std::vector<Level> m_picks;
    std::string m_correct;
    std::vector<std::string> m_options;
    std::mt19937 m_rng{ std::random_device{}() };
    int m_game = 0, m_streak = 0, m_score = 0, m_round = 0;

    static void say(CCLabelBMFont* label, std::string const& text, float scale) {
        label->setString(text.c_str());
        label->limitLabelWidth(400.f, scale, 0.1f);
    }

    void slot(int i, std::string const& text) {
        auto& s = m_slots[i];
        s.button->setVisible(!text.empty());
        s.label->setString(text.c_str());
        s.label->limitLabelWidth(s.width - 10.f, 0.45f, 0.1f);
    }

    CCLabelBMFont* line(char const* font, float y) {
        auto label = CCLabelBMFont::create("", font);
        label->setPosition({ 220.f, y });
        m_mainLayer->addChild(label);
        return label;
    }

    std::vector<Level> pool() {
        std::vector<Level> out;
        for (auto const& l : s_lists[0].levels) {
            int limit = RANGES[rangeIndex()];
            if (!l.legacy && !l.twoPlayer && (!limit || l.position <= limit)) out.push_back(l);
        }
        std::shuffle(out.begin(), out.end(), m_rng);
        return out;
    }

    int best(int value) {
        auto key = fmt::format("best-{}", m_game);
        int old = Mod::get()->getSavedValue<int>(key, 0);
        if (value > old) Mod::get()->setSavedValue(key, value);
        return std::max(value, old);
    }

    int typed() {
        return std::atoi(std::string(m_input->getString()).c_str());
    }

    bool setup() {
        if (!Popup::init(440.f, 300.f, "GJ_square05.png")) return false;
        decorate(m_mainLayer);
        m_buttonMenu->setZOrder(20);
        this->setTitle("AREDL Games");

        auto menu = CCMenu::create();
        menu->setPosition(CCPointZero);
        m_mainLayer->addChild(menu);

        char const* names[5] = { "Roulette", "Higher/Lower", "Guess Rank", "In Order", "Tag Quiz" };
        float tabs[5] = { 48.f, 134.f, 228.f, 313.f, 390.f };
        for (int i = 0; i < 5; i++) {
            makeButton(menu, names[i], { tabs[i], 250.f }, this, menu_selector(GamesPopup::onTab), 0.42f)->setTag(i);
        }

        for (int i = 0; i < 7; i++) {
            float width = i < 4 ? 180.f : 90.f;
            auto sprite = ButtonSprite::create("", static_cast<int>(width), true, "bigFont.fnt",
                i < 4 ? "GJ_button_02.png" : "GJ_button_01.png", 30.f, 0.6f);
            auto label = CCLabelBMFont::create("", "bigFont.fnt");
            auto content = sprite->getContentSize();
            label->setPosition({ content.width / 2, content.height / 2 + 1.f });
            sprite->addChild(label, 5);
            auto button = CCMenuItemSpriteExtra::create(sprite, this,
                i < 4 ? menu_selector(GamesPopup::onAnswer) : menu_selector(GamesPopup::onAction));
            button->setTag(i);
            button->setPosition(i < 4
                ? CCPoint { i % 2 == 0 ? 115.f : 325.f, i < 2 ? 130.f : 92.f }
                : CCPoint { 110.f + (i - 4) * 110.f, 25.f });
            menu->addChild(button);
            m_slots.push_back({ button, label, width });
        }

        makeButton(menu, "Gacha", { 80.f, 278.f }, this, menu_selector(GamesPopup::onGacha), 0.55f);
        {
            auto sprite = ButtonSprite::create("", 100, true, "bigFont.fnt", "GJ_button_04.png", 30.f, 0.6f);
            auto label = CCLabelBMFont::create("", "bigFont.fnt");
            auto content = sprite->getContentSize();
            label->setPosition({ content.width / 2, content.height / 2 + 1.f });
            sprite->addChild(label, 5);
            sprite->setScale(0.8f);
            auto button = CCMenuItemSpriteExtra::create(sprite, this, menu_selector(GamesPopup::onRange));
            button->setPosition({ 370.f, 278.f });
            menu->addChild(button);
            m_slots.push_back({ button, label, 100.f });
        }
        this->rangeText();

        m_head = line("goldFont.fnt", 215.f);
        m_sub = line("bigFont.fnt", 190.f);
        m_info = line("chatFont.fnt", 165.f);
        m_input = TextInput::create(120.f, "Number");
        m_input->setPosition({ 220.f, 58.f });
        m_mainLayer->addChild(m_input);

        for (int i = 0; i < 3; i++) {
            dance(m_mainLayer, 2 * i + 1, { -28.f, 60.f + i * 80.f }, 0.8f, 0.3f + i * 0.08f);
            dance(m_mainLayer, 10 - i, { 468.f, 60.f + i * 80.f }, 0.65f, 0.45f - i * 0.07f);
        }

        this->clear();
        say(m_head, "Loading...", 0.6f);
        withList(m_request, 0, [this] {
            if (!s_tagBusy[0]) loadTags(0);
            this->nextRound();
        });
        return true;
    }

    void rangeText() {
        int limit = RANGES[rangeIndex()];
        this->slot(7, limit ? fmt::format("Top {}", limit) : std::string("All levels"));
    }
    void onRange(CCObject*) {
        Mod::get()->setSavedValue("range", (rangeIndex() + 1) % 6);
        this->rangeText();
        m_streak = m_score = m_round = 0;
        if (s_lists[0].total > 0) this->nextRound();
    }
    void onGacha(CCObject*) { GachaPopup::create()->show(); }

    void clear() {
        for (int i = 0; i < 7; i++) this->slot(i, "");
        m_input->setVisible(false);
        m_input->setString("");
        say(m_head, "", 0.6f);
        say(m_sub, "", 0.4f);
    }

    // draws the next round of the current game
    void nextRound() {
        this->clear();
        auto levels = this->pool();
        if (levels.size() < 4) return say(m_head, "AREDL unavailable", 0.6f);
        int total = RANGES[rangeIndex()] ? RANGES[rangeIndex()] : s_lists[0].total;

        if (m_game == 0) {
            auto mod = Mod::get();
            int id = mod->getSavedValue<int>("roulette-id", 0);
            for (auto const& l : s_lists[0].levels) {
                if (l.id != id || l.twoPlayer) continue;
                say(m_head, fmt::format("{}  (#{})", l.name, l.position), 0.7f);
                say(m_sub, fmt::format("Get at least {}%   Skips: {}",
                    mod->getSavedValue<int>("roulette-target", 1),
                    mod->getSavedValue<int>("roulette-skips", 3)), 0.4f);
                m_input->setVisible(true);
                this->slot(0, "Give up");
                this->slot(4, "Submit %");
                this->slot(5, "Play");
                this->slot(6, "Skip");
                return;
            }
            say(m_head, "Demon Roulette", 0.7f);
            say(m_sub, "Reach the target % on random extremes", 0.4f);
            this->slot(4, "New run");
        }
        else if (m_game == 1 || m_game == 3) {
            int count = m_game == 1 ? 2 : 4;
            m_picks.assign(levels.begin(), levels.begin() + count);
            say(m_head, m_game == 1 ? "Which one is harder?" : "Tap hardest to easiest", 0.7f);
            say(m_sub, fmt::format("Streak {}   Best {}", m_streak, this->best(m_streak)), 0.4f);
            for (int i = 0; i < count; i++) this->slot(i, m_picks[i].name);
        }
        else if (m_game == 2) {
            if (m_round >= 5) {
                say(m_head, fmt::format("Score: {} / 500", m_score), 0.8f);
                say(m_sub, fmt::format("Best {}", this->best(m_score)), 0.4f);
                this->slot(4, "Again");
                return;
            }
            m_picks = { levels[0] };
            say(m_head, levels[0].name, 0.8f);
            say(m_sub, fmt::format("Rank 1-{}?   Round {}/5   Score {}", total, m_round + 1, m_score), 0.4f);
            m_input->setVisible(true);
            this->slot(4, "Guess");
        }
        else {
            for (auto const& l : levels) {
                std::vector<std::string> has, others;
                for (auto const& [id, tag] : s_tags) {
                    if (tag.plat != 0) continue;
                    bool on = std::find(l.tags.begin(), l.tags.end(), id) != l.tags.end();
                    (on ? has : others).push_back(tag.name);
                }
                if (has.empty() || others.size() < 3) continue;
                std::shuffle(has.begin(), has.end(), m_rng);
                std::shuffle(others.begin(), others.end(), m_rng);
                m_correct = has[0];
                m_options = { has[0], others[0], others[1], others[2] };
                std::shuffle(m_options.begin(), m_options.end(), m_rng);
                say(m_head, l.name, 0.8f);
                say(m_sub, fmt::format("Which tag does it have?  Streak {}  Best {}", m_streak, this->best(m_streak)), 0.4f);
                for (int i = 0; i < 4; i++) this->slot(i, m_options[i]);
                return;
            }
            say(m_head, "Tags still loading", 0.6f);
            this->slot(4, "Retry");
        }
    }

    void onTab(CCObject* sender) {
        m_game = static_cast<CCNode*>(sender)->getTag();
        m_streak = m_score = m_round = 0;
        say(m_info, "", 0.6f);
        if (s_lists[0].total > 0) this->nextRound();
    }

    void onAnswer(CCObject* sender) {
        int i = static_cast<CCNode*>(sender)->getTag();
        auto mod = Mod::get();
        if (m_game == 0) {
            mod->setSavedValue("roulette-id", 0);
            say(m_info, fmt::format("Run over at {}%", mod->getSavedValue<int>("roulette-target", 1)), 0.6f);
        }
        else if (m_game == 1) {
            auto const& a = m_picks[0];
            auto const& b = m_picks[1];
            bool right = m_picks[i].position == std::min(a.position, b.position);
            m_streak = right ? m_streak + 1 : 0;
            if (right) addCoins(25);
            say(m_info, fmt::format("{}  {} #{}, {} #{}", right ? "Right!" : "Wrong!",
                a.name, a.position, b.name, b.position), 0.6f);
        }
        else if (m_game == 3) {
            bool right = true;
            for (int j = 0; j < 4; j++) {
                if (m_slots[j].button->isVisible() && m_picks[j].position < m_picks[i].position) right = false;
            }
            if (right) {
                m_slots[i].button->setVisible(false);
                say(m_info, fmt::format("{} is #{}", m_picks[i].name, m_picks[i].position), 0.6f);
                for (int j = 0; j < 4; j++) {
                    if (m_slots[j].button->isVisible()) return;
                }
                m_streak++;
                addCoins(50);
            }
            else {
                m_streak = 0;
                auto sorted = m_picks;
                std::sort(sorted.begin(), sorted.end(), [](Level const& x, Level const& y) { return x.position < y.position; });
                std::string answer = "Wrong!";
                for (auto const& l : sorted) answer += fmt::format("  #{} {}", l.position, l.name);
                say(m_info, answer, 0.6f);
            }
        }
        else if (m_game == 4) {
            bool right = m_options[i] == m_correct;
            m_streak = right ? m_streak + 1 : 0;
            if (right) addCoins(25);
            say(m_info, right ? std::string("Right!") : "Wrong! It was " + m_correct, 0.6f);
        }
        this->nextRound();
    }

    void onAction(CCObject* sender) {
        int i = static_cast<CCNode*>(sender)->getTag();
        auto mod = Mod::get();
        if (m_game == 0) {
            int id = mod->getSavedValue<int>("roulette-id", 0);
            int target = mod->getSavedValue<int>("roulette-target", 1);
            int skips = mod->getSavedValue<int>("roulette-skips", 3);
            auto levels = this->pool();
            if (id == 0 || !m_input->isVisible()) {
                mod->setSavedValue("roulette-id", levels[0].id);
                mod->setSavedValue("roulette-target", 1);
                mod->setSavedValue("roulette-skips", 3);
                say(m_info, "", 0.6f);
            }
            else if (i == 5) return openLevelById(id);
            else if (i == 6) {
                if (skips <= 0) return say(m_info, "No skips left", 0.6f);
                mod->setSavedValue("roulette-skips", skips - 1);
                mod->setSavedValue("roulette-id", levels[0].id);
            }
            else {
                int got = this->typed();
                if (got < target || got > 100) return say(m_info, fmt::format("Type a % from {} to 100", target), 0.6f);
                mod->setSavedValue("roulette-id", got == 100 ? 0 : levels[0].id);
                mod->setSavedValue("roulette-target", got + 1);
                addCoins(50);
                say(m_info, got == 100 ? std::string("YOU WON THE ROULETTE!") : std::string("Nice! Next level"), 0.6f);
            }
        }
        else if (m_game == 2) {
            if (m_round >= 5) m_round = m_score = 0;
            else {
                int guess = this->typed();
                if (guess <= 0) return say(m_info, "Type a rank first", 0.6f);
                int points = std::max(0, 100 - std::abs(guess - m_picks[0].position) / 5);
                m_score += points;
                addCoins(points / 4);
                m_round++;
                say(m_info, fmt::format("{} was #{}: +{} points", m_picks[0].name, m_picks[0].position, points), 0.6f);
            }
        }
        this->nextRound();
    }

public:
    static GamesPopup* create() {
        auto popup = new GamesPopup;
        if (popup->setup()) {
            popup->autorelease();
            return popup;
        }
        delete popup;
        return nullptr;
    }
};

class ListsPopup : public geode::Popup {
    struct Row {
        std::string name, tag;
        int rank, id;
    };

    async::TaskHolder<web::WebResponse> m_request;
    std::vector<Row> m_items;
    CCNode* m_rows = nullptr;
    CCMenu* m_rowMenu = nullptr;
    CCLabelBMFont* m_name = nullptr;
    CCLabelBMFont* m_status = nullptr;
    CCLabelBMFont* m_debug = nullptr;
    int m_attempt = 0;
    std::string m_sample;
    TextInput* m_search = nullptr;
    std::string m_query;
    bool m_seenAny = false; // the site sent levels, even if none matched the search
    int m_source = 0, m_page = 0, m_netPage = 0, m_lo = 0, m_hi = 0, m_generation = 0;

    static inline std::map<std::string, matjson::Value> s_pages;
    static inline std::map<std::string, int> s_ids;
    static constexpr char const* ILL[4] = {
        "https://api.impossiblelevels.com/api/Levels/details",
        "https://api.impossiblelevels.com/api/Levels",
        "https://api.impossiblelevels.com/levels",
        "https://raw.githubusercontent.com/lightningstudiosx/illgacha/main/data/levels.json"
    };
    async::TaskHolder<web::WebResponse> m_idRequest;

    void fetchId() {
        int count = static_cast<int>(m_items.size());
        for (int i = m_page * 5; i < m_page * 5 + 5 && i < count; i++) {
            auto name = m_items[i].name;
            if (m_items[i].id > 0 || s_ids.count(name)) continue;
            std::string file;
            for (unsigned char c : name) {
                if (std::isalnum(c) || c == '-' || c == '_' || c == '.') file += static_cast<char>(c);
                else file += fmt::format("%{:02X}", static_cast<int>(c));
            }
            auto req = web::WebRequest();
            req.timeout(asp::Duration::fromSecs(20));
            auto url = "https://thespamchallengelist.pages.dev/data/" + file + ".json";
            m_idRequest.spawn(req.get(url), [this, name](web::WebResponse res) {
                int id = 0;
                if (res.ok()) {
                    if (auto result = res.json()) {
                        auto json = result.unwrap();
                        id = static_cast<int>(number(json, { "id" }));
                        if (id == 0) id = std::atoi(json["id"].asString().unwrapOr("0").c_str());
                    }
                }
                s_ids[name] = id;
                auto self = Ref<ListsPopup>(this);
                Loader::get()->queueInMainThread([self] { self->refresh(); });
            });
            return;
        }
    }

    static constexpr int FACES[4] = { 7, 8, 6, 9 };
    static constexpr char const* TITLES[7] = { "Easy Demons (hardest first)", "Medium Demons (hardest first)",
        "Hard Demons (hardest first)", "Insane Demons (hardest first)", "Impossible Levels List", "Challenge List (top 100)", "Spam Challenge List" };

    static void say(CCLabelBMFont* label, std::string const& text, float scale) {
        label->setString(text.c_str());
        label->limitLabelWidth(400.f, scale, 0.1f);
    }

    static double number(matjson::Value const& v, std::initializer_list<char const*> keys) {
        for (auto key : keys) {
            auto result = v[key].asDouble();
            if (result) return result.unwrap();
        }
        return 0;
    }

    void parse(matjson::Value const& json) {
        matjson::Value const* array = &json;
        if (!json.isArray()) array = json["levels"].isArray() ? &json["levels"] : &json["data"];
        if (!array->isArray()) return;
        int index = 0;
        for (auto const& item : *array) {
            index++;
            Row row;
            row.id = 0;
            if (item.isString()) {
                row.name = item.asString().unwrapOr("");
                if (row.name.empty()) continue;
                m_seenAny = true;
                if (!m_query.empty() && lower(row.name).find(m_query) == std::string::npos) continue;
                row.rank = index;
                m_items.push_back(row);
                continue;
            }
            row.name = item["name"].asString().unwrapOr(item["Meta"]["Name"].asString().unwrapOr(""));
            if (row.name.empty()) continue;
            m_seenAny = true;
            if (!m_query.empty() && lower(row.name).find(m_query) == std::string::npos) continue;
            row.rank = static_cast<int>(number(item, { "position", "rank", "placement" }));
            if (m_source < 4) {
                row.id = static_cast<int>(number(item, { "ID", "id", "LevelID", "levelID", "levelId", "level_id" }));
                if (row.id == 0) row.id = static_cast<int>(number(item["Meta"], { "ID", "id", "LevelID", "levelID", "levelId", "level_id" }));
                if (row.id == 0 && m_sample.empty()) m_sample = item.dump(0).substr(0, 220);
                row.rank = m_netPage * 25 + index;
                double tier = number(item, { "Rating", "rating" });
                int rounded = static_cast<int>(tier + 0.5);
                if (rounded < m_source * 5 + 1 || rounded > m_source * 5 + 5) continue;
                row.tag = fmt::format("Tier {:.0f}  {}", tier, item["Meta"]["Difficulty"].asString().unwrapOr(""));
            }
            else {
                row.id = static_cast<int>(number(item, { "level_id", "gdId", "gdID", "gd_id", "levelId", "levelID", "ingame_id" }));
                if (row.rank <= 0) row.rank = index;
            }
            m_items.push_back(row);
        }
        std::sort(m_items.begin(), m_items.end(), [](Row const& a, Row const& b) { return a.rank < b.rank; });
    }

    static std::string ladder(int source, int page) {
        return fmt::format("https://gdladder.com/api/levels?excludeUnrated=true&minRating={}&maxRating={}&sort=rating&sortDirection=desc&limit=25&page={}",
            source * 5 + 1, source * 5 + 5, page);
    }

    void fail(web::WebResponse const& res) {
        auto body = res.string().unwrapOr("").substr(0, 220);
        std::replace(body.begin(), body.end(), '\n', ' ');
        say(m_status, "Nothing loaded", 0.5f);
        if (res.code() == 429) return say(m_debug, "The site says slow down. Wait a minute, then tap the tab again.", 0.6f);
        say(m_debug, fmt::format("Screenshot this: {} {}", res.code(), body), 0.6f);
    }

    void pick(int source) {
        m_generation++;
        m_source = source;
        m_netPage = 0;
        m_attempt = 0;
        this->load();
    }

    void load(bool toEnd = false, bool skipEmpty = false) {
        m_items.clear();
        m_sample.clear();
        m_seenAny = false;
        m_page = 0;
        this->refresh();
        say(m_status, "Loading...", 0.5f);
        std::string url = m_source < 4 ? ladder(m_source, m_netPage)
            : m_source == 4 ? std::string(ILL[m_attempt])
            : m_source == 5 ? std::string("https://challengelist.gd/api/v2/demons/listed/?limit=100")
            : std::string("https://thespamchallengelist.pages.dev/data/_list.json");
        if (m_source < 4 && !m_query.empty()) {
            url += "&name=";
            for (unsigned char c : m_query) {
                if (std::isalnum(c)) url += static_cast<char>(c);
                else url += fmt::format("%{:02X}", static_cast<int>(c));
            }
        }
        // reuse pages already downloaded, so the sites aren't asked twice
        auto cached = s_pages.find(url);
        if (cached != s_pages.end()) {
            this->parse(cached->second);
            if (toEnd && !m_items.empty()) m_page = (static_cast<int>(m_items.size()) - 1) / 5;
            return this->refresh();
        }
        auto req = web::WebRequest();
        req.timeout(asp::Duration::fromSecs(m_source == 4 ? 12 : 30));
        m_request.spawn(req.get(url), [this, toEnd, skipEmpty, url](web::WebResponse res) {
            if (res.ok()) {
                if (auto json = res.json()) {
                    auto value = json.unwrap();
                    this->parse(value);
                    if (m_seenAny) s_pages[url] = value;
                }
            }
            if (skipEmpty && m_items.empty() && res.ok()) {
                m_netPage++;
                auto self = Ref<ListsPopup>(this);
                int generation = m_generation;
                Loader::get()->queueInMainThread([self, generation] {
                    if (generation == self->m_generation) self->load();
                });
                return;
            }
            if (toEnd && !m_items.empty()) m_page = (static_cast<int>(m_items.size()) - 1) / 5;
            this->refresh();
            if (!m_items.empty()) return;
            if (m_source == 4 && m_attempt < 3 && !m_seenAny) {
                m_attempt++;
                auto self = Ref<ListsPopup>(this);
                int generation = m_generation;
                Loader::get()->queueInMainThread([self, generation] {
                    if (generation == self->m_generation) self->load();
                });
                return;
            }
            if (res.ok() && m_netPage > 0) say(m_status, "End of this list, press <", 0.5f);
            else if (res.ok() && !m_query.empty()) say(m_status, "No matches on this tab", 0.5f);
            else this->fail(res);
        });
    }

    void refresh() {
        m_rows->removeAllChildren();
        m_rowMenu->removeAllChildren();
        say(m_debug, "", 0.6f);
        say(m_name, TITLES[m_source], 0.6f);
        m_name->limitLabelWidth(230.f, 0.6f, 0.1f);
        int count = static_cast<int>(m_items.size());
        for (int i = 0; i < 5 && m_page * 5 + i < count; i++) {
            auto& row = m_items[m_page * 5 + i];
            if (row.id == 0 && s_ids.count(row.name)) row.id = s_ids[row.name];
            float y = 190.f - i * 32.f;
            ccColor4B colors[7] = { ccc4(150, 60, 170, 225), ccc4(190, 40, 130, 225), ccc4(200, 40, 70, 225),
                ccc4(160, 20, 30, 225), ccc4(60, 40, 110, 225), ccc4(200, 90, 20, 225), ccc4(20, 140, 140, 225) };
            auto card = CCLayerColor::create(colors[m_source], 420.f, 30.f);
            card->setPosition({ 10.f, y - 15.f });
            m_rows->addChild(card);
            dance(m_rows, m_source < 4 ? FACES[m_source] : 10, { 28.f, y - 3.f }, 0.42f, 0.3f + i * 0.04f);
            auto idText = row.id > 0 ? fmt::format("ID {}", row.id)
                : std::string(m_source == 6 && !s_ids.count(row.name) ? "ID loading..." : "No ID");
            auto text = fmt::format("#{}  {}  ({})  {}", row.rank, row.name, idText, row.tag);
            auto label = CCLabelBMFont::create(text.c_str(), "bigFont.fnt");
            label->setAnchorPoint({ 0.f, 0.5f });
            label->setPosition({ 48.f, y });
            label->limitLabelWidth(262.f, 0.45f, 0.1f);
            m_rows->addChild(label);
            bool goal = row.id > 0 && isFavorite(row.id);
            makeButton(m_rowMenu, goal ? "Added" : "Goal", { 345.f, y }, this, menu_selector(ListsPopup::onGoal), 0.4f)->setTag(m_page * 5 + i);
            makeButton(m_rowMenu, "Play", { 402.f, y }, this, menu_selector(ListsPopup::onPlay), 0.45f)->setTag(m_page * 5 + i);
        }
        say(m_status, count ? fmt::format("Page {}", (m_source < 4 ? m_netPage * 5 : 0) + m_page + 1) : std::string(m_query.empty() ? "Nothing loaded" : "No matches on this tab"), 0.5f);
        if (m_source == 4 && m_attempt == 3 && count) say(m_status, fmt::format("Saved copy, page {}", m_page + 1), 0.5f);
        if (!m_sample.empty()) say(m_debug, "No ID? Screenshot this: " + m_sample, 0.45f);
        if (m_source == 6) this->fetchId();
    }

    void move(int pages) {
        int last = std::max(0, (static_cast<int>(m_items.size()) - 1) / 5);
        int next = m_page + pages;
        if (m_source < 4 && (next < 0 || next > last)) {
            int jump = std::abs(pages) > 1 ? 5 : 1;
            if (pages < 0 && m_netPage == 0) return;
            m_netPage = std::max(0, m_netPage + (pages > 0 ? jump : -jump));
            return this->load(pages == -1);
        }
        m_page = std::clamp(next, 0, last);
        this->refresh();
    }

    bool setup() {
        if (!Popup::init(440.f, 300.f, "GJ_square05.png")) return false;
        decorate(m_mainLayer);
        m_buttonMenu->setZOrder(20);
        this->setTitle("More Lists");

        auto menu = CCMenu::create();
        menu->setPosition(CCPointZero);
        m_mainLayer->addChild(menu);
        char const* tabs[7] = { "Easy", "Medium", "Hard", "Insane", "ILL", "Challenge", "Spam" };
        float spots[7] = { 36.f, 94.f, 155.f, 214.f, 264.f, 325.f, 400.f };
        for (int i = 0; i < 7; i++) {
            makeButton(menu, tabs[i], { spots[i], 245.f }, this, menu_selector(ListsPopup::onSwitch), 0.42f)->setTag(i);
        }
        makeButton(menu, "<<", { 40.f, 22.f }, this, menu_selector(ListsPopup::onBack));
        makeButton(menu, "<", { 100.f, 22.f }, this, menu_selector(ListsPopup::onPrev));
        makeButton(menu, ">", { 340.f, 22.f }, this, menu_selector(ListsPopup::onNext));
        makeButton(menu, ">>", { 400.f, 22.f }, this, menu_selector(ListsPopup::onForward));

        auto label = [this](char const* font, float y) {
            auto l = CCLabelBMFont::create("", font);
            l->setPosition({ 220.f, y });
            m_mainLayer->addChild(l, 7);
            return l;
        };
        m_name = label("goldFont.fnt", 218.f);
        m_name->setPosition({ 130.f, 218.f });

        m_search = TextInput::create(160.f, "Search name");
        m_search->setScale(0.75f);
        m_search->setPosition({ 326.f, 219.f });
        m_mainLayer->addChild(m_search, 7);
        makeButton(menu, "Go", { 410.f, 219.f }, this, menu_selector(ListsPopup::onSearch), 0.5f);
        m_status = label("goldFont.fnt", 22.f);
        m_debug = label("chatFont.fnt", 41.f);
        m_rows = CCNode::create();
        m_mainLayer->addChild(m_rows);
        m_rowMenu = CCMenu::create();
        m_rowMenu->setPosition(CCPointZero);
        m_mainLayer->addChild(m_rowMenu);
        this->pick(0);
        return true;
    }

    void onSearch(CCObject*) {
        m_query = lower(std::string(m_search->getString()));
        this->pick(m_source);
    }
    void onGoal(CCObject* sender) {
        auto const& row = m_items[static_cast<CCNode*>(sender)->getTag()];
        if (row.id <= 0) {
            FLAlertLayer::create("No ID", "There is no level ID for this one yet.", "OK")->show();
            return;
        }
        toggleFavorite(row.id, row.name);
        // redraw after the tapped button has finished its own work
        auto self = Ref<ListsPopup>(this);
        Loader::get()->queueInMainThread([self] { self->refresh(); });
    }
    void onSwitch(CCObject* sender) { this->pick(static_cast<CCNode*>(sender)->getTag()); }
    void onPrev(CCObject*) { this->move(-1); }
    void onNext(CCObject*) { this->move(1); }
    void onBack(CCObject*) { this->move(-10); }
    void onForward(CCObject*) { this->move(10); }
    void onPlay(CCObject* sender) {
        auto const& row = m_items[static_cast<CCNode*>(sender)->getTag()];
        if (row.id > 0) return openLevelById(row.id);
        FLAlertLayer::create("No ID", "There is no level ID for this one yet.", "OK")->show();
    }

public:
    static ListsPopup* create() {
        auto popup = new ListsPopup;
        if (popup->setup()) {
            popup->autorelease();
            return popup;
        }
        delete popup;
        return nullptr;
    }
};

namespace {
    int s_attempts = 0, s_newBests = 0; // since the game started

    std::vector<std::pair<int, std::string>> favorites() {
        std::istringstream in(Mod::get()->getSavedValue<std::string>("favs", std::string()));
        std::vector<std::pair<int, std::string>> out;
        std::string line;
        while (std::getline(in, line)) {
            auto bar = line.find('|');
            if (bar == std::string::npos) continue;
            out.push_back({ std::atoi(line.substr(0, bar).c_str()), line.substr(bar + 1) });
        }
        return out;
    }

    bool isFavorite(int id) {
        for (auto const& f : favorites()) if (f.first == id) return true;
        return false;
    }

    // adds or removes a goal, returns true if it is now a goal
    bool toggleFavorite(int id, std::string const& name) {
        auto list = favorites();
        bool had = isFavorite(id);
        std::string out;
        for (auto const& f : list) if (f.first != id) out += fmt::format("{}|{}\n", f.first, f.second);
        if (!had) out += fmt::format("{}|{}\n", id, name);
        Mod::get()->setSavedValue("favs", out);
        return !had;
    }

    // best end percent for every start percent
    std::map<int, int> runsOf(int id) {
        std::istringstream in(Mod::get()->getSavedValue<std::string>(fmt::format("runs-{}", id), std::string()));
        std::map<int, int> out;
        int start, end;
        char mark;
        while (in >> start >> mark >> end >> mark) out[start] = end;
        return out;
    }

    std::vector<int> deathsOf(int id) {
        std::istringstream in(Mod::get()->getSavedValue<std::string>(fmt::format("deaths-{}", id), std::string()));
        std::vector<int> out(10, 0);
        char mark;
        for (auto& count : out) if (!(in >> count >> mark)) break;
        return out;
    }

    void saveAttempt(int id, int start, int end) {
        // tiny differences count as the same start position
        for (auto const& [known, unused] : runsOf(id)) if (std::abs(start - known) <= 2) start = known;

        std::istringstream in(Mod::get()->getSavedValue<std::string>(fmt::format("reach-{}", id), std::string()));
        std::vector<int> reach(10, 0);
        char mark;
        for (auto& count : reach) if (!(in >> count >> mark)) break;
        std::string out;
        for (int i = 0; i < 10; i++) {
            if (i >= start / 10 && i <= std::min(end, 99) / 10) reach[i]++;
            out += fmt::format("{},", reach[i]);
        }
        Mod::get()->setSavedValue(fmt::format("reach-{}", id), out);
        s_attempts++;
        auto runs = runsOf(id);
        if (end > start && end > runs[start]) {
            runs[start] = end;
            std::string out;
            for (auto const& [a, b] : runs) if (b > a) out += fmt::format("{}:{},", a, b);
            Mod::get()->setSavedValue(fmt::format("runs-{}", id), out);
            s_newBests++;
            if (isFavorite(id)) {
                auto text = start == 0 ? fmt::format("New best: {}%!", end) : fmt::format("New run: {}-{}%!", start, end);
                Notification::create(text, NotificationIcon::Success)->show();
            }
        }
        if (end < 100) {
            auto deaths = deathsOf(id);
            deaths[std::clamp(end / 10, 0, 9)]++;
            std::string out;
            for (int count : deaths) out += fmt::format("{},", count);
            Mod::get()->setSavedValue(fmt::format("deaths-{}", id), out);
        }
    }
}

class PracticePopup : public geode::Popup {
    TextInput* m_input = nullptr;
    CCNode* m_lines = nullptr;
    int m_id = 0;

    void line(std::string const& value, float y, ccColor3B color) {
        auto label = CCLabelBMFont::create(value.c_str(), "bigFont.fnt");
        label->setPosition({ 220.f, y });
        label->limitLabelWidth(390.f, 0.42f, 0.1f);
        label->setColor(color);
        m_lines->addChild(label);
    }

    void plan() {
        m_lines->removeAllChildren();
        auto copies = Mod::get()->getSavedValue<std::string>(fmt::format("copies-{}", m_id), std::string());
        this->line(copies.empty() ? std::string("No start pos copy linked yet") : "Linked copies: " + copies, 188.f, { 150, 210, 255 });

        auto runs = runsOf(m_id);
        if (runs.empty()) {
            this->line("Play the level or your copy, and runs show up here", 150.f, { 255, 255, 255 });
            return;
        }
        // where you die, compared with how often you get there
        auto died = deathsOf(m_id);
        std::istringstream in(Mod::get()->getSavedValue<std::string>(fmt::format("reach-{}", m_id), std::string()));
        char mark;
        int reached = 0, worstPart = -1, worstDied = 0, worstReached = 0;
        float worstRate = 0.f;
        for (int i = 0; i < 10 && (in >> reached >> mark); i++) {
            if (reached < 3) continue;
            float rate = static_cast<float>(died[i]) / reached;
            if (rate > worstRate) { worstRate = rate; worstPart = i; worstDied = died[i]; worstReached = reached; }
        }
        this->line(worstPart < 0 ? std::string("Play a few more attempts to find your weak spot")
            : fmt::format("Struggling most: {}-{}% (died {} of {} times)", worstPart * 10, worstPart * 10 + 10,
                worstDied, worstReached), 165.f, { 255, 110, 110 });

        // the start positions are whatever you have actually started from
        std::vector<int> points = { 0 };
        for (auto const& [start, end] : runs) if (start > 0 && start < 100 && points.size() < 6) points.push_back(start);
        points.push_back(100);
        float y = 140.f;
        int focusA = -1, focusB = 0;
        float worst = 2.f;
        for (int i = 0; i + 1 < static_cast<int>(points.size()); i++) {
            int a = points[i], b = points[i + 1], best = std::max(a, runs[a]);
            bool done = best >= b;
            this->line(done ? fmt::format("{}-{}%: done", a, b) : fmt::format("{}-{}%: best so far {}-{}%", a, b, a, best),
                y, done ? ccColor3B{ 110, 255, 110 } : ccColor3B{ 255, 255, 255 });
            y -= 15.f;
            float got = static_cast<float>(best - a) / std::max(1, b - a);
            if (!done && got < worst) { worst = got; focusA = a; focusB = b; }
        }
        this->line(focusA < 0 ? std::string("All parts done. Now link them into longer runs!")
            : fmt::format("Practice now: {}-{}%", focusA, focusB), 30.f, { 255, 220, 60 });
    }

    bool setup(int id, std::string const& name) {
        if (!Popup::init(440.f, 300.f, "GJ_square05.png")) return false;
        m_id = id;
        decorate(m_mainLayer);
        m_buttonMenu->setZOrder(20);
        this->setTitle("Practice Plan");

        auto title = CCLabelBMFont::create(name.c_str(), "goldFont.fnt");
        title->setPosition({ 220.f, 247.f });
        title->limitLabelWidth(380.f, 0.6f, 0.1f);
        m_mainLayer->addChild(title);

        m_input = TextInput::create(220.f, "Start pos copy level ID");
        m_input->setFilter("0123456789");
        m_input->setPosition({ 165.f, 218.f });
        m_mainLayer->addChild(m_input);

        auto menu = CCMenu::create();
        menu->setPosition(CCPointZero);
        m_mainLayer->addChild(menu);
        makeButton(menu, "Link", { 310.f, 218.f }, this, menu_selector(PracticePopup::onLink));
        makeButton(menu, "Play copy", { 385.f, 218.f }, this, menu_selector(PracticePopup::onPlay), 0.45f);

        m_lines = CCNode::create();
        m_mainLayer->addChild(m_lines, 7);
        this->plan();
        return true;
    }

    void onLink(CCObject*) {
        std::string typed = std::string(m_input->getString());
        int copy = std::atoi(typed.c_str());
        if (copy <= 0) return;
        Mod::get()->setSavedValue(fmt::format("link-{}", copy), m_id);
        Mod::get()->setSavedValue(fmt::format("copy-{}", m_id), copy);
        auto key = fmt::format("copies-{}", m_id);
        auto copies = Mod::get()->getSavedValue<std::string>(key, std::string());
        if (copies.find(std::to_string(copy)) == std::string::npos) {
            Mod::get()->setSavedValue(key, copies + std::to_string(copy) + " ");
        }
        this->plan();
    }

    void onPlay(CCObject*) {
        int copy = Mod::get()->getSavedValue<int>(fmt::format("copy-{}", m_id), 0);
        if (copy > 0) openLevelById(copy);
        else FLAlertLayer::create("No copy", "Type the ID and press Link first.", "OK")->show();
    }

public:
    static PracticePopup* create(int id, std::string const& name) {
        auto popup = new PracticePopup;
        if (popup->setup(id, name)) {
            popup->autorelease();
            return popup;
        }
        delete popup;
        return nullptr;
    }
};

class GoalsPopup : public geode::Popup {
    async::TaskHolder<web::WebResponse> m_request;
    CCNode* m_rows = nullptr;
    CCMenu* m_rowMenu = nullptr;
    CCLabelBMFont* m_head = nullptr;
    std::vector<std::pair<int, std::string>> m_items;
    int m_page = 0;
    bool m_stones = false;

    void row(int i, std::string const& title, std::string const& sub) {
        float y = 205.f - i * 34.f;
        auto card = CCLayerColor::create(m_stones ? ccc4(30, 90, 170, 230) : ccc4(130, 90, 20, 230), 420.f, 32.f);
        card->setPosition({ 10.f, y - 16.f });
        m_rows->addChild(card);
        std::string lines[2] = { title, sub };
        for (int n = 0; n < 2; n++) {
            auto label = CCLabelBMFont::create(lines[n].c_str(), n == 0 ? "bigFont.fnt" : "chatFont.fnt");
            label->setAnchorPoint({ 0.f, 0.5f });
            label->setPosition({ 18.f, n == 0 ? y + 7.f : y - 8.f });
            label->limitLabelWidth(218.f, n == 0 ? 0.45f : 0.55f, 0.1f);
            m_rows->addChild(label);
        }
    }

    void button(char const* text, float x, int i, int tag, SEL_MenuHandler fn) {
        makeButton(m_rowMenu, text, { x, 205.f - i * 34.f }, this, fn, 0.38f)->setTag(tag);
    }

    void refresh() {
        m_stones = false;
        m_rows->removeAllChildren();
        m_rowMenu->removeAllChildren();
        m_items = favorites();
        int count = static_cast<int>(m_items.size());
        int pages = std::max(1, (count + 4) / 5);
        m_page = (m_page + pages) % pages;
        auto head = count == 0 ? std::string("Tap the star on a level page to add it")
            : fmt::format("Today: {} attempts, {} new bests   {}/{}", s_attempts, s_newBests, m_page + 1, pages);
        m_head->setString(head.c_str());
        m_head->limitLabelWidth(400.f, 0.55f, 0.1f);

        for (int i = 0; i < 5 && m_page * 5 + i < count; i++) {
            int index = m_page * 5 + i;
            int id = m_items[index].first;
            std::string rank;
            for (auto const& l : s_lists[0].levels) {
                if (l.id == id && !l.twoPlayer) rank = fmt::format("  #{}", l.position);
            }
            auto runs = runsOf(id);
            int longest = 0, from = 0;
            for (auto const& [a, b] : runs) if (b - a > longest) { longest = b - a; from = a; }
            this->row(i, m_items[index].second + rank, fmt::format("ID {}   Best {}%   Longest run {}-{}%",
                id, std::max(runs[0], bestPercent(id)), from, from + longest));
            this->button("Practice", 262.f, i, index, menu_selector(GoalsPopup::onPractice));
            this->button("Stats", 307.f, i, index, menu_selector(GoalsPopup::onStats));
            this->button("Stones", 348.f, i, index, menu_selector(GoalsPopup::onStones));
            this->button("Play", 390.f, i, index, menu_selector(GoalsPopup::onPlay));
            this->button("X", 420.f, i, index, menu_selector(GoalsPopup::onRemove));
        }
    }

    // five easier extremes that share the most tags with the goal
    void stones(int id) {
        Level const* goal = nullptr;
        for (auto const& l : s_lists[0].levels) if (l.id == id && !l.twoPlayer) goal = &l;
        if (!goal) {
            FLAlertLayer::create("Stepping Stones", "This only works for extremes on AREDL.", "OK")->show();
            return;
        }
        auto shared = [goal](Level const& l) {
            int n = 0;
            for (auto const& tag : l.tags) n += std::find(goal->tags.begin(), goal->tags.end(), tag) != goal->tags.end();
            return n;
        };
        std::vector<Level> options;
        for (auto const& l : s_lists[0].levels) {
            if (!l.legacy && !l.twoPlayer && l.position > goal->position + 20 && l.position <= goal->position + 400) options.push_back(l);
        }
        std::stable_sort(options.begin(), options.end(), [&shared](Level const& a, Level const& b) { return shared(a) > shared(b); });
        if (options.size() > 5) options.resize(5);
        if (options.empty()) {
            FLAlertLayer::create("Stepping Stones", "This is already near the easy end of AREDL.", "OK")->show();
            return;
        }
        std::sort(options.begin(), options.end(), [](Level const& a, Level const& b) { return a.position > b.position; });

        auto head = fmt::format("Stepping stones to #{} (easiest first)", goal->position);
        std::vector<std::pair<int, std::string>> steps;
        m_stones = true;
        m_rows->removeAllChildren();
        m_rowMenu->removeAllChildren();
        m_head->setString(head.c_str());
        m_head->limitLabelWidth(400.f, 0.55f, 0.1f);
        for (int i = 0; i < static_cast<int>(options.size()); i++) {
            auto const& l = options[i];
            this->row(i, fmt::format("Step {}: {}  #{}", i + 1, l.name, l.position),
                fmt::format("ID {}   {} tags in common", l.id, shared(l)));
            this->button("Play", 390.f, i, l.id, menu_selector(GoalsPopup::onStepPlay));
        }
    }

    // rebuild after the tapped button has finished its own work
    void later(int stonesFor) {
        auto self = Ref<GoalsPopup>(this);
        Loader::get()->queueInMainThread([self, stonesFor] {
            if (stonesFor) self->stones(stonesFor);
            else self->refresh();
        });
    }

    bool setup() {
        if (!Popup::init(440.f, 300.f, "GJ_square05.png")) return false;
        decorate(m_mainLayer);
        m_buttonMenu->setZOrder(20);
        this->setTitle("My Goals");

        m_head = CCLabelBMFont::create("", "goldFont.fnt");
        m_head->setPosition({ 220.f, 245.f });
        m_mainLayer->addChild(m_head, 7);
        m_rows = CCNode::create();
        m_mainLayer->addChild(m_rows);
        m_rowMenu = CCMenu::create();
        m_rowMenu->setPosition(CCPointZero);
        m_mainLayer->addChild(m_rowMenu);

        auto menu = CCMenu::create();
        menu->setPosition(CCPointZero);
        m_mainLayer->addChild(menu, 8);
        makeButton(menu, "<", { 120.f, 36.f }, this, menu_selector(GoalsPopup::onPrev));
        makeButton(menu, "Back to goals", { 220.f, 36.f }, this, menu_selector(GoalsPopup::onBack), 0.5f);
        makeButton(menu, ">", { 320.f, 36.f }, this, menu_selector(GoalsPopup::onNext));

        this->refresh();
        withList(m_request, 0, [this] { this->refresh(); });
        return true;
    }

    void onPrev(CCObject*) { m_page--; this->refresh(); }
    void onNext(CCObject*) { m_page++; this->refresh(); }
    void onBack(CCObject*) { this->refresh(); }
    void onPlay(CCObject* s) { openLevelById(m_items[static_cast<CCNode*>(s)->getTag()].first); }
    void onPractice(CCObject* s) {
        auto const& item = m_items[static_cast<CCNode*>(s)->getTag()];
        PracticePopup::create(item.first, item.second)->show();
    }
    void onStepPlay(CCObject* s) { openLevelById(static_cast<CCNode*>(s)->getTag()); }
    void onStones(CCObject* s) { this->later(m_items[static_cast<CCNode*>(s)->getTag()].first); }
    void onRemove(CCObject* s) {
        auto item = m_items[static_cast<CCNode*>(s)->getTag()];
        toggleFavorite(item.first, item.second);
        this->later(0);
    }
    void onStats(CCObject* s) {
        auto const& item = m_items[static_cast<CCNode*>(s)->getTag()];
        std::string text = "<cy>Best runs</c>\n";
        for (auto const& [a, b] : runsOf(item.first)) text += fmt::format("{}-{}%   ", a, b);
        text += "\n<cr>Where you die</c>\n";
        auto deaths = deathsOf(item.first);
        int most = std::max(1, *std::max_element(deaths.begin(), deaths.end()));
        for (int i = 0; i < 10; i++) {
            if (deaths[i]) text += fmt::format("{}0%: {} {}\n", i, std::string(std::max(1, deaths[i] * 20 / most), '='), deaths[i]);
        }
        FLAlertLayer::create(nullptr, item.second.c_str(), text, "OK", nullptr, 340.f)->show();
    }

public:
    static GoalsPopup* create() {
        auto popup = new GoalsPopup;
        if (popup->setup()) {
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
        if (!Popup::init(440.f, 300.f, "GJ_square05.png")) return false;
        decorate(m_mainLayer);
        m_buttonMenu->setZOrder(20);
        this->setTitle("AREDL v2.7");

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
        makeButton(menu, "LISTS", { 75.f, 279.f }, this, menu_selector(ListPopup::onLists), 0.65f);
        makeButton(menu, "Goals", { 335.f, 279.f }, this, menu_selector(ListPopup::onGoals), 0.55f);
        makeButton(menu, "Games", { 390.f, 279.f }, this, menu_selector(ListPopup::onGames), 0.55f);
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
            auto name = this->text(fmt::format("{}  {}  (ID {})", rank, l.name, l.id), "bigFont.fnt",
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
    void onLists(CCObject*) { ListsPopup::create()->show(); }
    void onGoals(CCObject*) { GoalsPopup::create()->show(); }
    void onGames(CCObject*) { GamesPopup::create()->show(); }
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

class $modify(AredlLevelLayer, LevelInfoLayer) {
    struct Fields {
        async::TaskHolder<web::WebResponse> request;
        CCLabelBMFont* label = nullptr;
    };

    void onStar(CCObject* sender) {
        std::string name = m_level->m_levelName;
        bool on = toggleFavorite(m_level->m_levelID.value(), name);
        auto button = static_cast<CCMenuItemSpriteExtra*>(sender);
        if (auto star = static_cast<CCSprite*>(button->getNormalImage())) {
            star->setColor(on ? ccColor3B{ 255, 255, 255 } : ccColor3B{ 90, 90, 90 });
        }
        Notification::create(on ? "Added to My Goals" : "Removed from My Goals", NotificationIcon::Success)->show();
    }

    bool init(GJGameLevel* level, bool challenge) {
        if (!LevelInfoLayer::init(level, challenge)) return false;

        if (auto star = CCSprite::createWithSpriteFrameName("GJ_bigStar_001.png")) {
            star->setScale(0.55f);
            if (!isFavorite(level->m_levelID.value())) star->setColor({ 90, 90, 90 });
            auto button = CCMenuItemSpriteExtra::create(star, this, menu_selector(AredlLevelLayer::onStar));
            auto menu = CCMenu::createWithItem(button);
            menu->setPosition({ 75.f, CCDirector::get()->getWinSize().height - 23.f });
            menu->setID("goal-menu"_spr);
            this->addChild(menu, 10);
        }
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

class $modify(AredlPlayLayer, PlayLayer) {
    struct Fields {
        int start = 0;
    };

    // which goal does this attempt belong to? 0 means don't track
    int goal() {
        if (!m_level || m_level->isPlatformer() || m_isPracticeMode) return 0;
        int id = m_level->m_levelID.value();
        int original = static_cast<int>(m_level->m_originalLevel);
        for (int candidate : { id, original }) {
            if (candidate <= 0) continue;
            int linked = Mod::get()->getSavedValue<int>(fmt::format("link-{}", candidate), 0);
            if (linked > 0) return linked;
            if (isFavorite(candidate)) return candidate;
        }
        return m_level->m_stars.value() == 10 ? id : 0;
    }

    void resetLevel() {
        PlayLayer::resetLevel();
        m_fields->start = static_cast<int>(this->getCurrentPercent());
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        bool wasDead = player && player->m_isDead;
        PlayLayer::destroyPlayer(player, object);
        if (!wasDead && player == m_player1 && player->m_isDead && this->goal()) {
            saveAttempt(this->goal(), m_fields->start, static_cast<int>(this->getCurrentPercent()));
        }
    }

    void levelComplete() {
        if (this->goal()) saveAttempt(this->goal(), m_fields->start, 100);
        PlayLayer::levelComplete();
    }
};
