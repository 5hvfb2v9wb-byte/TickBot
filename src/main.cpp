#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <gdr/gdr.hpp>
#include <array>
#include <cstring>
#include <sstream>

using namespace geode::prelude;

enum class Mode { Off, Record, Play };

struct Input { int tick; int button; bool p1; bool down; };

static Mode s_mode = Mode::Off;
static std::vector<Input> s_inputs;
static size_t s_next = 0;
static bool s_injecting = false;
static bool s_resetting = false;

static std::filesystem::path macroPath() {
    auto name = Mod::get()->getSettingValue<std::string>("macro-name");
    if (name.empty()) name = "macro1";
    return Mod::get()->getSaveDir() / (name + ".tbm");
}

static void notify(std::string const& text) {
    Notification::create(text, NotificationIcon::Info)->show();
}

static void saveMacro() {
    if (s_inputs.empty()) return notify("Nothing to save");
    std::ostringstream out;
    for (auto const& i : s_inputs)
        out << i.tick << ' ' << i.button << ' ' << i.p1 << ' ' << i.down << '\n';
    auto res = file::writeString(macroPath(), out.str());
    notify(res ? "Macro saved" : "Save failed");
}

static bool loadMacro() {
    auto res = file::readString(macroPath());
    if (!res) return false;
    std::istringstream in(res.unwrap());
    s_inputs.clear();
    Input i;
    while (in >> i.tick >> i.button >> i.p1 >> i.down) s_inputs.push_back(i);
    return !s_inputs.empty();
}

class $modify(GJBaseGameLayer) {
    void handleButton(bool down, int button, bool isPlayer1) {
        if (PlayLayer::get()) {
            // ignore real taps while a macro is playing
            if (s_mode == Mode::Play && !s_injecting) return;
            if (s_mode == Mode::Record && !s_resetting)
                s_inputs.push_back({ m_gameState.m_currentProgress, button, isPlayer1, down });
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        if (PlayLayer::get() && s_mode == Mode::Play) {
            int tick = m_gameState.m_currentProgress;
            while (s_next < s_inputs.size() && s_inputs[s_next].tick <= tick) {
                auto i = s_inputs[s_next++];
                s_injecting = true;
                this->handleButton(i.down, i.button, i.p1);
                s_injecting = false;
            }
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }
};

class $modify(PlayLayer) {
    void resetLevel() {
        s_resetting = true;
        PlayLayer::resetLevel();
        s_resetting = false;

        int tick = m_gameState.m_currentProgress;
        if (s_mode == Mode::Record) {
            // drop inputs made after the checkpoint we respawned at
            std::erase_if(s_inputs, [tick](Input const& i) { return i.tick >= tick; });
            // release anything still recorded as held
            std::array<std::array<bool, 4>, 2> held{};
            for (auto const& i : s_inputs)
                if (i.button > 0 && i.button < 4) held[i.p1][i.button] = i.down;
            for (int p = 0; p < 2; p++)
                for (int b = 1; b < 4; b++)
                    if (held[p][b]) s_inputs.push_back({ tick, b, p == 1, false });
        }
        s_next = 0;
        while (s_next < s_inputs.size() && s_inputs[s_next].tick < tick) s_next++;
    }

    void levelComplete() {
        PlayLayer::levelComplete();
        if (s_mode == Mode::Record) saveMacro();
        s_mode = Mode::Off;
    }

    void onQuit() {
        s_mode = Mode::Off;
        PlayLayer::onQuit();
    }
};

struct TickReplay : gdr::Replay<TickReplay, gdr::Input<>> {
    TickReplay() : Replay("TickBot", 1) {}
};

static std::filesystem::path exportPath(char const* ext) {
    return macroPath().replace_extension(ext);
}

static void exportGdr2() {
    TickReplay r;
    r.gameVersion = 22091;
    r.framerate = 240.0;
    r.duration = s_inputs.back().tick / 240.f;
    if (auto level = PlayLayer::get()->m_level) {
        r.levelInfo.id = level->m_levelID.value();
        r.levelInfo.name = level->m_levelName;
        r.platformer = level->isPlatformer();
    }
    for (auto const& i : s_inputs)
        r.inputs.push_back(gdr::Input<>(i.tick, i.button, !i.p1, i.down));
    auto data = r.exportData();
    if (!data.isOk()) return notify("GDR2 export failed");
    auto res = file::writeBinary(exportPath(".gdr2"), data.unwrap());
    notify(res ? "Saved .gdr2" : "Save failed");
}

// minimal MessagePack writer for the legacy .gdr format
struct Pack {
    ByteVector d;
    void be(uint64_t v, int n) { while (n--) d.push_back((v >> (n * 8)) & 0xff); }
    void map(int n) { d.push_back(0x80 | n); }
    void u(uint32_t v) { d.push_back(0xce); be(v, 4); }
    void b(bool v) { d.push_back(v ? 0xc3 : 0xc2); }
    void f(double v) { uint64_t x; std::memcpy(&x, &v, 8); d.push_back(0xcb); be(x, 8); }
    void s(std::string const& v) {
        d.push_back(0xda); be(v.size(), 2);
        d.insert(d.end(), v.begin(), v.end());
    }
};

static void exportGdr() {
    auto level = PlayLayer::get()->m_level;
    Pack p;
    p.map(12);
    p.s("gameVersion"); p.f(2.2091);
    p.s("version"); p.f(1.0);
    p.s("description"); p.s("");
    p.s("author"); p.s("");
    p.s("duration"); p.f(s_inputs.back().tick / 240.0);
    p.s("framerate"); p.f(240.0);
    p.s("seed"); p.u(0);
    p.s("coins"); p.u(0);
    p.s("ldm"); p.b(false);
    p.s("bot"); p.map(2); p.s("name"); p.s("TickBot"); p.s("version"); p.s("0.3.0");
    p.s("level"); p.map(2); p.s("id"); p.u(level->m_levelID.value());
    p.s("name"); p.s(level->m_levelName);
    p.s("inputs"); p.d.push_back(0xdd); p.be(s_inputs.size(), 4);
    for (auto const& i : s_inputs) {
        p.map(4);
        p.s("frame"); p.u(i.tick);
        p.s("btn"); p.u(i.button);
        p.s("2p"); p.b(!i.p1);
        p.s("down"); p.b(i.down);
    }
    auto res = file::writeBinary(exportPath(".gdr"), p.d);
    notify(res ? "Saved .gdr" : "Save failed");
}

static void chooseFormat() {
    if (s_inputs.empty()) return notify("Nothing to save");
    createQuickPopup("Save macro", "Choose a format", ".gdr", ".gdr2",
        [](auto, bool second) { second ? exportGdr2() : exportGdr(); });
}

class BotPopup : public Popup {
    PauseLayer* m_pause = nullptr;

    bool init(PauseLayer* pause) {
        if (!Popup::init(240.f, 190.f)) return false;
        m_pause = pause;
        this->setTitle("TickBot");

        auto status = s_mode == Mode::Record ? "Recording" : s_mode == Mode::Play ? "Playing" : "Idle";
        auto label = CCLabelBMFont::create(
            fmt::format("{} - {} inputs", status, s_inputs.size()).c_str(), "chatFont.fnt");
        label->setPosition({ 120.f, 145.f });
        m_mainLayer->addChild(label);

        auto add = [&](char const* text, float x, float y, SEL_MenuHandler cb) {
            auto btn = CCMenuItemSpriteExtra::create(ButtonSprite::create(text), this, cb);
            btn->setPosition({ x, y });
            m_buttonMenu->addChild(btn);
        };
        add("Record", 70.f, 110.f, menu_selector(BotPopup::onRecord));
        add("Play", 170.f, 110.f, menu_selector(BotPopup::onPlay));
        add("Stop", 70.f, 68.f, menu_selector(BotPopup::onStop));
        add("Save", 170.f, 68.f, menu_selector(BotPopup::onSave));
        return true;
    }

    void start(Mode mode) {
        auto pause = m_pause;
        s_mode = mode;
        this->onClose(nullptr);
        pause->onRestartFull(nullptr);
    }

    void onRecord(CCObject*) { s_inputs.clear(); start(Mode::Record); }

    void onPlay(CCObject*) {
        if (!loadMacro() && s_inputs.empty()) return notify("No macro found");
        start(Mode::Play);
    }

    void onStop(CCObject*) {
        if (s_mode == Mode::Record) saveMacro();
        s_mode = Mode::Off;
        notify("Stopped");
        this->onClose(nullptr);
    }

    void onSave(CCObject*) { chooseFormat(); }

public:
    static BotPopup* create(PauseLayer* pause) {
        auto ret = new BotPopup();
        if (ret->init(pause)) { ret->autorelease(); return ret; }
        delete ret;
        return nullptr;
    }
};

class $modify(BotPauseLayer, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        auto spr = CCSprite::create("bot.png"_spr);
        auto menu = CCMenu::create();
        menu->addChild(CCMenuItemSpriteExtra::create(spr, this, menu_selector(BotPauseLayer::onBot)));
        menu->setPosition({ 40.f, CCDirector::get()->getWinSize().height / 2 });
        this->addChild(menu, 20);
    }

    void onBot(CCObject*) { BotPopup::create(this)->show(); }
};
