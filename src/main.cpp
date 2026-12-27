#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/ui/TextInput.hpp>
#include <sstream>
#include <chrono>
using namespace geode::prelude;

struct BotInput { int tick, button, down, p1; };
enum class BotState { Idle, Record, Play };

static BotState g_state = BotState::Idle;
static std::vector<BotInput> g_events;
static size_t g_next = 0;
static bool g_inject = false;
static int g_maxLate = 0, g_played = 0, g_ticks = 0;
static double g_tps = 0;
static std::string g_name = "macro1";

using Names = std::vector<std::string>;
static Names macroNames() {
    return Mod::get()->getSavedValue<Names>("names");
}
static std::string macroData(std::string const& n) {
    return Mod::get()->getSavedValue<std::string>("macro-" + n);
}
static void storeMacro(std::string const& n, std::string const& data) {
    Mod::get()->setSavedValue<std::string>("macro-" + n, data);
    auto names = macroNames();
    if (std::find(names.begin(), names.end(), n) == names.end()) names.push_back(n);
    Mod::get()->setSavedValue<Names>("names", names);
    (void)Mod::get()->saveData();
}
static void removeMacro(std::string const& n) {
    auto names = macroNames();
    std::erase(names, n);
    Mod::get()->setSavedValue<Names>("names", names);
    Mod::get()->setSavedValue<std::string>("macro-" + n, "");
    (void)Mod::get()->saveData();
}
static bool validName(std::string const& n) {
    return !n.empty() && n.find_first_of("/\\.") == std::string::npos;
}
static std::string serialize() {
    std::ostringstream o;
    o << "PBM1\n";
    for (auto& e : g_events) o << e.tick << ' ' << e.button << ' ' << e.down << ' ' << e.p1 << '\n';
    return o.str();
}
static bool parse(std::string const& text) {
    std::istringstream in(text);
    std::string head;
    in >> head;
    if (head != "PBM1") return false;
    std::vector<BotInput> out;
    BotInput e;
    while (in >> e.tick >> e.button >> e.down >> e.p1) {
        if (e.tick < 0 || e.button < 1 || e.button > 3) return false;
        out.push_back(e);
    }
    std::stable_sort(out.begin(), out.end(), [](auto& a, auto& b) { return a.tick < b.tick; });
    g_events = std::move(out);
    return true;
}
static void send(GJBaseGameLayer* l, bool down, int button, bool p1) {
    g_inject = true;
    l->handleButton(down, button, p1);
    g_inject = false;
}
static void releaseAll() {
    if (auto l = PlayLayer::get())
        for (int b = 1; b <= 3; b++) { send(l, false, b, true); send(l, false, b, false); }
}
static void setState(BotState s) {
    releaseAll();
    g_state = s;
}

class $modify(GJBaseGameLayer) {
    void handleButton(bool down, int button, bool p1) {
        // sentuhan manual diabaikan saat playback
        if (g_state == BotState::Play && !g_inject && PlayLayer::get()) return;
        GJBaseGameLayer::handleButton(down, button, p1);
        if (g_state == BotState::Record && !g_inject && PlayLayer::get())
            g_events.push_back({ (int)m_gameState.m_currentProgress, button, down, p1 });
    }
    void processCommands(float dt, bool half, bool last) {
        GJBaseGameLayer::processCommands(dt, half, last);
        if (!PlayLayer::get()) return;
        g_ticks++;
        if (g_state != BotState::Play) return;
        int now = m_gameState.m_currentProgress;
        while (g_next < g_events.size() && g_events[g_next].tick <= now) {
            auto e = g_events[g_next++];
            g_maxLate = std::max(g_maxLate, now - e.tick);
            g_played++;
            send(this, e.down, e.button, e.p1);
        }
    }
};

class $modify(PetrichorPlay, PlayLayer) {
    struct Fields { std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now(); };
    void resetLevel() {
        releaseAll();
        PlayLayer::resetLevel();
        int now = m_gameState.m_currentProgress;
        if (g_state == BotState::Record) {
            // potong input setelah checkpoint, lalu lepas tombol yang tertahan
            std::erase_if(g_events, [&](auto& e) { return e.tick >= now; });
            bool held[2][4] = {};
            for (auto& e : g_events) held[e.p1][e.button] = e.down;
            for (int p = 0; p < 2; p++)
                for (int b = 1; b <= 3; b++)
                    if (held[p][b]) g_events.push_back({ now, b, 0, p });
        }
        g_next = 0;
        while (g_next < g_events.size() && g_events[g_next].tick < now) g_next++;
        g_maxLate = g_played = 0;
    }
    void postUpdate(float dt) {
        PlayLayer::postUpdate(dt);
        auto t = std::chrono::steady_clock::now();
        double s = std::chrono::duration<double>(t - m_fields->last).count();
        if (s >= 1) { g_tps = g_ticks / s; g_ticks = 0; m_fields->last = t; }
    }
    void levelComplete() {
        bool old = m_isTestMode;
        if (g_state != BotState::Idle && Mod::get()->getSettingValue<bool>("safe-mode")) m_isTestMode = true;
        PlayLayer::levelComplete();
        m_isTestMode = old;
    }
    void destroyPlayer(PlayerObject* p, GameObject* o) {
        bool old = m_isTestMode;
        if (g_state != BotState::Idle && Mod::get()->getSettingValue<bool>("safe-mode")) m_isTestMode = true;
        PlayLayer::destroyPlayer(p, o);
        m_isTestMode = old;
    }
    void onQuit() {
        setState(BotState::Idle);
        PlayLayer::onQuit();
    }
};

class BotPopup : public geode::Popup {
    CCNode* m_page = nullptr;
    CCMenu* m_menu = nullptr;
    TextInput* m_input = nullptr;
    int m_tab = 0, m_sel = 0;

    void label(std::string const& s, float y, float scale = .45f) {
        auto l = CCLabelBMFont::create(s.c_str(), "bigFont.fnt");
        l->setScale(scale);
        l->limitLabelWidth(340, scale, .1f);
        l->setPosition({ 190, y });
        m_page->addChild(l);
    }
    template <class F>
    void button(char const* text, float x, float y, F fn, bool active = false) {
        auto spr = ButtonSprite::create(text, "bigFont.fnt", active ? "GJ_button_02.png" : "GJ_button_05.png", .7f);
        spr->setScale(.6f);
        auto b = CCMenuItemExt::createSpriteExtra(spr, [fn](auto) { fn(); });
        b->setPosition({ x, y });
        m_menu->addChild(b);
    }
    // bangun ulang di frame berikutnya supaya tombol yang ditekan tidak langsung dihapus
    void refresh() {
        Loader::get()->queueInMainThread([self = Ref(this)] { self->build(); });
    }
    void build() {
        if (m_page) m_page->removeFromParent();
        m_input = nullptr;
        m_page = CCNode::create();
        m_mainLayer->addChild(m_page);
        m_menu = CCMenu::create();
        m_menu->setPosition({ 0, 0 });
        m_page->addChild(m_menu);
        char const* tabs[] = { "Home", "Macros", "Editor", "Timing" };
        for (int i = 0; i < 4; i++)
            button(tabs[i], 65 + i * 83, 200, [this, i] { m_tab = i; refresh(); }, m_tab == i);
        if (m_tab == 0) home();
        else if (m_tab == 1) macros();
        else if (m_tab == 2) editor();
        else timing();
    }
    void home() {
        char const* st[] = { "Siap", "Merekam", "Memutar" };
        label(fmt::format("Status: {}", st[(int)g_state]), 155);
        label(fmt::format("{} ({} event)", g_name, g_events.size()), 130);
        button("Rekam", 100, 85, [this] {
            g_events.clear(); setState(BotState::Record); restart();
        });
        button("Putar", 190, 85, [this] {
            if (g_events.empty()) return;
            setState(BotState::Play); restart();
        });
        button("Stop", 280, 85, [this] { setState(BotState::Idle); refresh(); });
        label("Rekam dan Putar mengulang level dari awal / checkpoint", 45, .3f);
    }
    void restart() {
        auto pl = PlayLayer::get();
        auto pause = CCScene::get()->getChildByType<PauseLayer>(0);
        this->onClose(nullptr);
        if (pause) pause->onResume(nullptr);
        if (pl) pl->resetLevel();
    }
    void macros() {
        m_input = TextInput::create(200, "nama macro");
        m_input->setString(g_name);
        m_input->setPosition({ 190, 165 });
        m_page->addChild(m_input);
        button("Simpan", 60, 130, [this] {
            auto n = m_input->getString();
            if (!validName(n)) return;
            g_name = n;
            storeMacro(n, serialize());
            refresh();
        });
        button("Ganti nama", 165, 130, [this] {
            auto n = m_input->getString();
            auto names = macroNames();
            if (!validName(n) || std::find(names.begin(), names.end(), n) != names.end()) return;
            if (std::find(names.begin(), names.end(), g_name) == names.end()) return;
            storeMacro(n, macroData(g_name));
            removeMacro(g_name);
            g_name = n;
            refresh();
        });
        button("Hapus", 280, 130, [this] {
            createQuickPopup("Hapus", fmt::format("Hapus {}?", g_name), "Batal", "Hapus", [this, self = Ref(this)](auto, bool yes) {
                if (!yes) return;
                removeMacro(g_name);
                refresh();
            });
        });
        button("Ekspor (salin)", 110, 100, [] { geode::utils::clipboard::write(serialize()); });
        button("Impor (tempel)", 270, 100, [this] {
            setState(BotState::Idle);
            if (!parse(geode::utils::clipboard::read())) FLAlertLayer::create("Gagal", "Data macro tidak valid", "OK")->show();
            refresh();
        });
        button("Cari", 340, 165, [this] { g_name = m_input->getString(); refresh(); });
        auto names = macroNames();
        std::sort(names.begin(), names.end());
        bool exact = std::find(names.begin(), names.end(), g_name) != names.end();
        int row = 0;
        for (auto& n : names) {
            if (!exact && n.find(g_name) == std::string::npos) continue;
            button(n.c_str(), 100 + (row % 2) * 180, 70 - (row / 2) * 25, [this, n] {
                setState(BotState::Idle);
                if (parse(macroData(n))) g_name = n;
                refresh();
            }, n == g_name);
            if (++row == 6) break;
        }
    }
    void editor() {
        if (g_events.empty()) return label("Belum ada input", 110);
        m_sel = std::clamp(m_sel, 0, (int)g_events.size() - 1);
        int first = m_sel / 4 * 4;
        for (int i = first; i < std::min(first + 4, (int)g_events.size()); i++) {
            auto& e = g_events[i];
            auto s = fmt::format("#{} tick {} P{} tombol {} {}", i + 1, e.tick, e.p1 ? 1 : 2, e.button, e.down ? "tekan" : "lepas");
            button(s.c_str(), 190, 165 - (i - first) * 25, [this, i] { m_sel = i; refresh(); }, i == m_sel);
        }
        auto shift = [this](int d) {
            setState(BotState::Idle);
            // dibatasi event tetangga supaya urutan tidak berubah
            int lo = m_sel ? g_events[m_sel - 1].tick : 0;
            int hi = m_sel + 1 < (int)g_events.size() ? g_events[m_sel + 1].tick : INT_MAX;
            g_events[m_sel].tick = std::clamp(g_events[m_sel].tick + d, lo, hi);
            refresh();
        };
        button("<<", 40, 45, [this] { m_sel -= 4; refresh(); });
        button("-1", 100, 45, [shift] { shift(-1); });
        button("+1", 160, 45, [shift] { shift(1); });
        button("Hapus", 240, 45, [this] {
            setState(BotState::Idle);
            g_events.erase(g_events.begin() + m_sel);
            refresh();
        });
        button(">>", 330, 45, [this] { m_sel += 4; refresh(); });
    }
    void timing() {
        label(fmt::format("TPS terukur: {:.1f}", g_tps), 155);
        label(fmt::format("Input diputar: {} / {}", g_played, g_events.size()), 125);
        label(fmt::format("Keterlambatan maks: {} tick", g_maxLate), 95);
        label("TPS custom belum didukung di versi ini", 55, .35f);
    }
    bool init() {
        if (!Popup::init(380.f, 250.f)) return false;
        setTitle("Petrichor Bot");
        m_bgSprite->setColor({ 35, 55, 75 });
        build();
        return true;
    }
public:
    static BotPopup* create() {
        auto p = new BotPopup();
        if (p->init()) { p->autorelease(); return p; }
        delete p;
        return nullptr;
    }
};

class $modify(PetrichorPause, PauseLayer) {
    void customSetup() {
        PauseLayer::customSetup();
        auto menu = CCMenu::create();
        auto spr = ButtonSprite::create("Petrichor");
        spr->setScale(.55f);
        spr->setColor({ 120, 230, 255 });
        menu->addChild(CCMenuItemExt::createSpriteExtra(spr, [](auto) { BotPopup::create()->show(); }));
        menu->setPosition({ 60, 25 });
        this->addChild(menu, 20);
    }
};
