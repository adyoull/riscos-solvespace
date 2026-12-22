//-----------------------------------------------------------------------------
// The RISC OS desktop (Wimp) platform layer: windows, menus, the editor
// overlay, dialogues, timers and settings.
//
// Each SolveSpace window is an ordinary Wimp window with an OpenGL ES 2
// surface over its visible area, made with riscos-mesa's EGL. RISC3D decides
// at run time whether that draws on the GPU or in software.
//
// How it maps on to the desktop:
//  * There is no menu bar on RISC OS. The main menu opens when Menu (the
//    middle button) is clicked over a window. Dragging with Menu held is
//    SolveSpace's middle-button drag (rotate), so the menu opens when the
//    button is released without the pointer having moved.
//  * Select is the left button and Adjust is the right button (pan, and
//    SolveSpace's own context menu).
//  * The editor overlay is a small window with a writable icon, opened as
//    a menu, so a click elsewhere or Escape closes it.
//  * Message boxes are Wimp_ReportError boxes with their own buttons.
//  * Saving uses a save box: drag the file icon to a directory display, or
//    type a full name. Opening asks for a file to be dragged to a window.
//  * Settings are kept in Choices:SolveSpace.Settings.
//
// Written for the riscos-crossdev toolchain (UnixLib). MIT licence, as the
// rest of the RISC OS port's own files; SolveSpace itself is GPL v3 or later.
//-----------------------------------------------------------------------------
#if defined(_OPENMP)
#include <omp.h>
#endif
#include "solvespace.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <list>
#include <map>
#include <dirent.h>
#include <unistd.h>

#include <kernel.h>
#include <swis.h>

#define EGL_EGLEXT_PROTOTYPES 1
#include <EGL/egl.h>
#include <EGL/eglext_riscos.h>
#include <GLES2/gl2.h>

#if defined(__riscos__) && !defined(RISCOS_HOST_TEST)
#   include <unixlib/local.h>
#endif

#ifndef OS_Pointer
#   define OS_Pointer 0x64
#endif
#ifndef URI_Dispatch
#   define URI_Dispatch 0x4E381
#endif

namespace SolveSpace {
namespace Platform {

//-----------------------------------------------------------------------------
// Small helpers
//-----------------------------------------------------------------------------

enum {
    EV_NULL = 0, EV_REDRAW = 1, EV_OPEN = 2, EV_CLOSE = 3, EV_PTR_LEAVE = 4,
    EV_PTR_ENTER = 5, EV_CLICK = 6, EV_DRAG_END = 7, EV_KEY = 8, EV_MENU = 9,
    EV_SCROLL = 10, EV_MESSAGE = 17, EV_MESSAGE_RECORDED = 18, EV_MESSAGE_ACK = 19
};

enum {
    MSG_QUIT = 0, MSG_DATASAVE = 1, MSG_DATASAVEACK = 2, MSG_DATALOAD = 3,
    MSG_DATALOADACK = 4, MSG_DATAOPEN = 5, MSG_PREQUIT = 8, MSG_MODECHANGE = 0x400C1,
    MSG_MENUSDELETED = 0x400C9
};

enum { BTN_ADJUST = 1, BTN_MENU = 2, BTN_SELECT = 4, BTN_DRAG_ADJUST = 16, BTN_DRAG_SELECT = 64 };

static const int TASK_WORD = 0x4B534154;       // "TASK"

// SWI blocks hold addresses in 32-bit words. On RISC OS a pointer is one; the
// host tests keep their memory below 2 GB so that this is true there too.
static inline int Addr(const void *p) { return (int)(intptr_t)p; }

static _kernel_oserror *Swi(int number, _kernel_swi_regs *r) {
    return _kernel_swi(number, r, r);
}

static unsigned NowCs() {
    _kernel_swi_regs r = {};
    Swi(OS_ReadMonotonicTime, &r);
    return (unsigned)r.r[0];
}

static int ReadVduVariable(int variable) {
    int in[2] = { variable, -1 }, out[2] = { 0, 0 };
    _kernel_swi_regs r = {};
    r.r[0] = Addr(in);
    r.r[1] = Addr(out);
    Swi(OS_ReadVduVariables, &r);
    return out[0];
}

// Is Shift (which = -1) or Ctrl (which = -2) held down?
static bool KeyDown(int which) {
    _kernel_swi_regs r = {};
    r.r[0] = 129;
    r.r[1] = which & 0xff;
    r.r[2] = 0xff;
    if(Swi(OS_Byte, &r) != NULL) return false;
    return (r.r[1] & 0xff) == 0xff;
}

static bool CapsLockOn() {
    // OS_Byte 202 reads the keyboard status byte: bit 4 is set when Caps
    // Lock is off.
    _kernel_swi_regs r = {};
    r.r[0] = 202;
    r.r[1] = 0;
    r.r[2] = 0xff;
    if(Swi(OS_Byte, &r) != NULL) return false;
    return (r.r[1] & 0x10) == 0;
}

// The desktop's text is Latin-1 (unless the user chose a UTF-8 alphabet,
// which SolveSpace's mostly ASCII interface survives either way).
static std::string ToLatin1(const std::string &utf8) {
    std::string out;
    for(size_t i = 0; i < utf8.size(); ) {
        unsigned char c = (unsigned char)utf8[i];
        if(c < 0x80) {
            out += (char)c;
            i++;
        } else if((c & 0xe0) == 0xc0 && i + 1 < utf8.size()) {
            unsigned code = ((c & 0x1f) << 6) | ((unsigned char)utf8[i + 1] & 0x3f);
            out += (code >= 0xa0 && code <= 0xff) ? (char)code : '?';
            i += 2;
        } else {
            out += '?';
            i++;
            while(i < utf8.size() && ((unsigned char)utf8[i] & 0xc0) == 0x80) i++;
        }
    }
    return out;
}

static std::string FromLatin1(const std::string &latin1) {
    std::string out;
    for(char ch : latin1) {
        unsigned char c = (unsigned char)ch;
        if(c < 0x80) {
            out += (char)c;
        } else {
            out += (char)(0xc0 | (c >> 6));
            out += (char)(0x80 | (c & 0x3f));
        }
    }
    return out;
}

// Text for the Wimp: Latin-1, one line, no control characters.
static std::string WimpText(const std::string &utf8) {
    std::string text = ToLatin1(utf8);
    for(char &c : text) {
        if((unsigned char)c < 32 || c == 127) c = ' ';
    }
    return text;
}

static void CopyText(char *buffer, size_t size, const std::string &text) {
    size_t n = text.size() < size - 1 ? text.size() : size - 1;
    memcpy(buffer, text.data(), n);
    buffer[n] = 0;
}

// A string from the Wimp ends at any control character.
static std::string TextFromWimp(const char *text, size_t max) {
    size_t n = 0;
    while(n < max && (unsigned char)text[n] >= 32) n++;
    return std::string(text, n);
}

// "ADFS::Disc.$.Parts.bracket/slvs" <-> "/ADFS::Disc/$/Parts/bracket.slvs"
static std::string UnixPathFromRiscos(const std::string &riscos) {
#if defined(__riscos__) && !defined(RISCOS_HOST_TEST)
    char buffer[1024];
    if(__unixify_std(riscos.c_str(), buffer, sizeof(buffer),
                     __RISCOSIFY_FILETYPE_NOTSPECIFIED) != NULL) {
        return buffer;
    }
#endif
    return riscos;
}

static std::string RiscosPathFromUnix(const std::string &unixPath) {
#if defined(__riscos__) && !defined(RISCOS_HOST_TEST)
    char buffer[1024];
    int filetype;
    if(__riscosify_std(unixPath.c_str(), 0, buffer, sizeof(buffer), &filetype) != NULL) {
        return buffer;
    }
#endif
    return unixPath;
}

static std::string ReadVariable(const char *name) {
    const char *value = getenv(name);
    return value != NULL ? value : "";
}

//-----------------------------------------------------------------------------
// Fatal errors
//-----------------------------------------------------------------------------

static int taskHandle = 0;

static void CloseDownWimp() {
    if(taskHandle != 0) {
        _kernel_swi_regs r = {};
        r.r[0] = taskHandle;
        r.r[1] = TASK_WORD;
        Swi(Wimp_CloseDown, &r);
        taskHandle = 0;
    }
}

void FatalError(const std::string &message) {
    struct { int number; char text[252]; } error = {};
    error.number = 255;
    CopyText(error.text, sizeof(error.text), WimpText(message));
    fprintf(stderr, "Fatal error: %s\n", message.c_str());
    _kernel_swi_regs r = {};
    r.r[0] = Addr(&error);
    r.r[1] = 1;                      // an OK button
    r.r[2] = Addr("SolveSpace");
    Swi(Wimp_ReportError, &r);
    CloseDownWimp();
    _exit(1);
}

//-----------------------------------------------------------------------------
// Settings: Choices:SolveSpace.Settings, one "key=value" a line
//-----------------------------------------------------------------------------

class SettingsImplRiscos final : public Settings {
public:
    std::map<std::string, std::string> values;
    bool dirty = false;

    static std::string Escape(const std::string &value) {
        std::string out;
        for(char c : value) {
            if(c == '\\')      out += "\\\\";
            else if(c == '\n') out += "\\n";
            else               out += c;
        }
        return out;
    }

    static std::string Unescape(const std::string &value) {
        std::string out;
        for(size_t i = 0; i < value.size(); i++) {
            if(value[i] == '\\' && i + 1 < value.size()) {
                i++;
                out += value[i] == 'n' ? '\n' : value[i];
            } else {
                out += value[i];
            }
        }
        return out;
    }

    SettingsImplRiscos() {
        // OS_File 17: is it there, and how long is it?
        _kernel_swi_regs r = {};
        r.r[0] = 17;
        r.r[1] = Addr("Choices:SolveSpace.Settings");
        if(Swi(OS_File, &r) != NULL || r.r[0] != 1) return;
        std::string data((size_t)r.r[4], '\0');
        if(data.empty()) return;
        r.r[0] = 16;                 // load it at the address in R2
        r.r[1] = Addr("Choices:SolveSpace.Settings");
        r.r[2] = Addr(&data[0]);
        r.r[3] = 0;
        if(Swi(OS_File, &r) != NULL) return;

        size_t pos = 0;
        while(pos < data.size()) {
            size_t end = data.find('\n', pos);
            if(end == std::string::npos) end = data.size();
            std::string line = data.substr(pos, end - pos);
            size_t eq = line.find('=');
            if(eq != std::string::npos) {
                values[line.substr(0, eq)] = Unescape(line.substr(eq + 1));
            }
            pos = end + 1;
        }
    }

    void Save() {
        if(!dirty) return;
        dirty = false;

        std::string data;
        for(auto &it : values) {
            data += it.first + "=" + Escape(it.second) + "\n";
        }
        _kernel_swi_regs r = {};
        r.r[0] = 8;                  // create the directory (no error if it exists)
        r.r[1] = Addr("<Choices$Write>.SolveSpace");
        r.r[4] = 0;
        Swi(OS_File, &r);
        r.r[0] = 10;                 // save memory as a file of type Text
        r.r[1] = Addr("<Choices$Write>.SolveSpace.Settings");
        r.r[2] = 0xFFF;
        r.r[4] = Addr(data.data());
        r.r[5] = Addr(data.data() + data.size());
        Swi(OS_File, &r);
    }

    ~SettingsImplRiscos() { Save(); }

    void Set(const std::string &key, const std::string &value) {
        auto it = values.find(key);
        if(it != values.end() && it->second == value) return;
        values[key] = value;
        dirty = true;
    }

    void FreezeInt(const std::string &key, uint32_t value) override {
        Set(key, ssprintf("%u", (unsigned)value));
    }
    uint32_t ThawInt(const std::string &key, uint32_t defaultValue) override {
        auto it = values.find(key);
        if(it == values.end()) return defaultValue;
        return (uint32_t)strtoul(it->second.c_str(), NULL, 10);
    }

    void FreezeFloat(const std::string &key, double value) override {
        Set(key, ssprintf("%.17g", value));
    }
    double ThawFloat(const std::string &key, double defaultValue) override {
        auto it = values.find(key);
        if(it == values.end()) return defaultValue;
        return strtod(it->second.c_str(), NULL);
    }

    void FreezeString(const std::string &key, const std::string &value) override {
        Set(key, value);
    }
    std::string ThawString(const std::string &key, const std::string &defaultValue) override {
        auto it = values.find(key);
        if(it == values.end()) return defaultValue;
        return it->second;
    }
};

static std::shared_ptr<SettingsImplRiscos> settingsImpl;

SettingsRef GetSettings() {
    if(!settingsImpl) {
        settingsImpl = std::make_shared<SettingsImplRiscos>();
    }
    return settingsImpl;
}

//-----------------------------------------------------------------------------
// Timers
//-----------------------------------------------------------------------------

class TimerImplRiscos;
static std::vector<TimerImplRiscos *> timers;

class TimerImplRiscos final : public Timer {
public:
    bool     armed = false;
    unsigned deadline = 0;           // centiseconds, OS_ReadMonotonicTime

    TimerImplRiscos() { timers.push_back(this); }

    ~TimerImplRiscos() {
        timers.erase(std::remove(timers.begin(), timers.end(), this), timers.end());
    }

    void RunAfter(unsigned milliseconds) override {
        deadline = NowCs() + (milliseconds + 9) / 10;
        armed = true;
    }
};

TimerRef CreateTimer() {
    return std::make_shared<TimerImplRiscos>();
}

// Runs the timers that are due. Returns whether any ran.
static bool RunTimers() {
    unsigned now = NowCs();
    std::vector<TimerImplRiscos *> due;
    for(TimerImplRiscos *timer : timers) {
        if(timer->armed && (int)(timer->deadline - now) <= 0) due.push_back(timer);
    }
    for(TimerImplRiscos *timer : due) {
        // An earlier callback may have destroyed this one.
        if(std::find(timers.begin(), timers.end(), timer) == timers.end()) continue;
        if(!timer->armed) continue;
        timer->armed = false;
        if(timer->onTimeout) {
            std::function<void()> callback = timer->onTimeout;
            callback();
        }
    }
    return !due.empty();
}

//-----------------------------------------------------------------------------
// The event loop's shared state
//-----------------------------------------------------------------------------

class WindowImplRiscos;
class MenuImplRiscos;

static bool quitRequested = false;
static int  modalDepth = 0;           // a file dialogue is open: the windows ignore input
static int  iconBarIcon = -1;
static bool gpuPresent = false;       // RISC3D is loaded: frames may go to the GPU

static int  xEig = 1, yEig = 1;       // OS units per pixel, as shifts
static int  screenWidth = 2560, screenHeight = 1440;       // OS units

static std::vector<WindowImplRiscos *> windows;

static void ReadMode() {
    xEig = ReadVduVariable(4);
    yEig = ReadVduVariable(5);
    screenWidth  = (ReadVduVariable(11) + 1) << xEig;
    screenHeight = (ReadVduVariable(12) + 1) << yEig;
}

static WindowImplRiscos *focusWindow = NULL;    // the last of our windows given the caret
static void RestoreFocus();

static void StepEventLoop();
static void RunUntil(const std::function<bool()> &done) {
    while(!quitRequested && !done()) StepEventLoop();
}

//-----------------------------------------------------------------------------
// Menus
//-----------------------------------------------------------------------------

class MenuItemImplRiscos final : public MenuItem {
public:
    std::string     label;
    std::string     accelerator;
    Indicator       indicator = Indicator::NONE;
    bool            enabled = true;
    bool            active = false;
    bool            separatorAfter = false;
    std::shared_ptr<MenuImplRiscos> subMenu;

    void SetAccelerator(KeyboardEvent accel) override {
        // RISC OS style: ^ for Ctrl, an up arrow (&8B) for Shift.
        accelerator.clear();
        if(accel.shiftDown)   accelerator += '\x8b';
        if(accel.controlDown) accelerator += '^';
        if(accel.key == KeyboardEvent::Key::FUNCTION) {
            accelerator += ssprintf("F%d", accel.num);
        } else if(accel.chr == '\t') {
            accelerator += "Tab";
        } else if(accel.chr == ' ') {
            accelerator += "Space";
        } else if(accel.chr == '\x1b') {
            accelerator += "Esc";
        } else if(accel.chr == '\x7f') {
            accelerator += "Del";
        } else if(accel.chr != 0) {
            accelerator += (char)toupper((int)(accel.chr & 0x7f));
        }
    }

    void SetIndicator(Indicator type) override { indicator = type; }
    void SetEnabled(bool value) override { enabled = value; }
    void SetActive(bool value) override { active = value; }
};

// What is on screen as a Wimp menu right now.
static struct {
    std::shared_ptr<MenuImplRiscos> root;       // keeps the items alive
    std::string                     title;
    int                            *block = NULL;
    int                             x = 0, y = 0;
    bool                            open = false;
    std::list<std::vector<int>>     blocks;     // the Wimp reads these while it's open
    std::list<std::string>          strings;
} wimpMenu;

class MenuImplRiscos final : public Menu, public std::enable_shared_from_this<MenuImplRiscos> {
public:
    std::vector<std::shared_ptr<MenuItemImplRiscos>> items;

    MenuItemRef AddItem(const std::string &label, std::function<void()> onTrigger,
                        bool mnemonics) override {
        auto item = std::make_shared<MenuItemImplRiscos>();
        std::string text;
        for(size_t i = 0; i < label.size(); i++) {
            // "&File" marks a mnemonic, which RISC OS menus don't have.
            if(mnemonics && label[i] == '&') {
                if(i + 1 < label.size() && label[i + 1] == '&') text += label[++i];
                continue;
            }
            text += label[i];
        }
        item->label = text;
        item->onTrigger = onTrigger;
        items.push_back(item);
        return item;
    }

    MenuRef AddSubMenu(const std::string &label) override {
        auto item = std::static_pointer_cast<MenuItemImplRiscos>(AddItem(label, NULL, true));
        item->subMenu = std::make_shared<MenuImplRiscos>();
        return item->subMenu;
    }

    void AddSeparator() override {
        if(!items.empty()) items.back()->separatorAfter = true;
    }

    void Clear() override { items.clear(); }

    // Builds the Wimp's menu block for this menu and its submenus.
    int *Build(const std::string &title) {
        size_t count = items.empty() ? 1 : items.size();
        wimpMenu.blocks.emplace_back(7 + 6 * count, 0);
        int *block = wimpMenu.blocks.back().data();

        std::string shortTitle = WimpText(title).substr(0, 12);
        memcpy(block, shortTitle.c_str(), shortTitle.size() + (shortTitle.size() < 12 ? 1 : 0));
        char *colours = (char *)block + 12;
        colours[0] = 7;              // title text black
        colours[1] = 2;              // title bar grey
        colours[2] = 7;              // item text black
        colours[3] = 0;              // item background white
        block[5] = 44;               // height of each item, OS units
        block[6] = 0;                // gap between items

        size_t widest = shortTitle.size();
        for(size_t i = 0; i < count; i++) {
            int *entry = &block[7 + 6 * i];
            std::string text;
            int flags = 0, iconFlags = 0x07000121;      // text, filled, indirected, black
            entry[1] = -1;
            if(items.empty()) {
                text = "(empty)";
                iconFlags |= 1 << 22;                   // shaded
            } else {
                MenuItemImplRiscos *item = items[i].get();
                text = WimpText(item->label);
                if(!item->accelerator.empty()) text += "  " + item->accelerator;
                if(item->indicator != MenuItem::Indicator::NONE && item->active) flags |= 1;
                if(item->separatorAfter && i + 1 < count) flags |= 2;
                if(!item->enabled) iconFlags |= 1 << 22;
                if(item->subMenu) entry[1] = Addr(item->subMenu->Build(item->label));
            }
            if(i + 1 == count) flags |= 0x80;           // the last item
            wimpMenu.strings.push_back(text);
            std::string &stored = wimpMenu.strings.back();
            entry[0] = flags;
            entry[2] = iconFlags;
            entry[3] = Addr(stored.c_str());
            entry[4] = -1;
            entry[5] = (int)stored.size() + 1;
            if(stored.size() > widest) widest = stored.size();
        }
        block[4] = (int)(widest + 1) * 16;              // width, OS units
        return block;
    }

    // Opens this menu at (x, y), the top left corner, as the current Wimp menu.
    void Open(const std::string &title, int x, int y) {
        // The Wimp reads the old blocks until the new menu replaces them.
        std::list<std::vector<int>> oldBlocks;
        std::list<std::string> oldStrings;
        oldBlocks.swap(wimpMenu.blocks);
        oldStrings.swap(wimpMenu.strings);

        wimpMenu.root  = shared_from_this();
        wimpMenu.title = title;
        wimpMenu.block = Build(title);
        wimpMenu.x = x;
        wimpMenu.y = y;
        wimpMenu.open = true;

        _kernel_swi_regs r = {};
        r.r[1] = Addr(wimpMenu.block);
        r.r[2] = x;
        r.r[3] = y;
        Swi(Wimp_CreateMenu, &r);
    }

    void PopUp() override {
        int pointer[5] = {};
        _kernel_swi_regs r = {};
        r.r[1] = Addr(pointer);
        Swi(Wimp_GetPointerInfo, &r);
        Open("SolveSpace", pointer[0] - 64, pointer[1]);
        // The caller's menu only lives until this returns.
        std::shared_ptr<MenuImplRiscos> self = shared_from_this();
        RunUntil([&] { return !(wimpMenu.open && wimpMenu.root == self); });
    }
};

MenuRef CreateMenu() {
    return std::make_shared<MenuImplRiscos>();
}

class MenuBarImplRiscos final : public MenuBar {
public:
    std::shared_ptr<MenuImplRiscos> root = std::make_shared<MenuImplRiscos>();

    MenuRef AddSubMenu(const std::string &label) override {
        return root->AddSubMenu(label);
    }

    void Clear() override { root->Clear(); }
};

MenuBarRef GetOrCreateMainMenu(bool *unique) {
    // One menu tree for the whole application, opened from any window.
    static std::shared_ptr<MenuBarImplRiscos> mainMenu;
    if(!mainMenu) mainMenu = std::make_shared<MenuBarImplRiscos>();
    *unique = true;
    return mainMenu;
}

static void CloseWimpMenu() {
    _kernel_swi_regs r = {};
    r.r[1] = -1;
    Swi(Wimp_CreateMenu, &r);
    wimpMenu.open = false;
}

// Menu_Selection: block is the list of item numbers, ending with -1.
static void HandleMenuSelection(const int *selection) {
    if(!wimpMenu.open || !wimpMenu.root) return;

    std::shared_ptr<MenuImplRiscos> menu = wimpMenu.root;
    std::shared_ptr<MenuItemImplRiscos> chosen;
    for(int level = 0; level < 16 && selection[level] != -1; level++) {
        if(!menu || selection[level] < 0 || (size_t)selection[level] >= menu->items.size()) {
            chosen = NULL;
            break;
        }
        chosen = menu->items[selection[level]];
        menu = chosen->subMenu;
    }

    // Adjust keeps the menu open, by RISC OS convention.
    int pointer[5] = {};
    _kernel_swi_regs r = {};
    r.r[1] = Addr(pointer);
    Swi(Wimp_GetPointerInfo, &r);
    bool keepOpen = (pointer[2] & BTN_ADJUST) != 0;

    std::shared_ptr<MenuImplRiscos> root = wimpMenu.root;
    std::string title = wimpMenu.title;
    int x = wimpMenu.x, y = wimpMenu.y;
    if(!keepOpen) wimpMenu.open = false;

    if(chosen && chosen->enabled && !chosen->subMenu && chosen->onTrigger) {
        std::function<void()> callback = chosen->onTrigger;
        callback();
    }

    // Reopen it as it now is (ticks may have changed), unless the choice
    // opened something else.
    if(keepOpen && wimpMenu.open && wimpMenu.root == root) {
        root->Open(title, x, y);
    }
}

//-----------------------------------------------------------------------------
// Windows
//-----------------------------------------------------------------------------

static EGLDisplay eglDisplay = EGL_NO_DISPLAY;
static EGLConfig  eglConfig;

static void InitEgl() {
    if(eglDisplay != EGL_NO_DISPLAY) return;

    eglDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if(eglDisplay == EGL_NO_DISPLAY || !eglInitialize(eglDisplay, NULL, NULL)) {
        FatalError("OpenGL (EGL) could not be started.");
    }
    static const EGLint configAttributes[] = {
        EGL_RENDERABLE_TYPE,    EGL_OPENGL_ES2_BIT,
        EGL_SURFACE_TYPE,       EGL_WINDOW_BIT,
        EGL_DEPTH_SIZE,         24,
        EGL_NONE
    };
    EGLint count = 0;
    if(!eglChooseConfig(eglDisplay, configAttributes, &eglConfig, 1, &count) || count < 1) {
        FatalError("No OpenGL ES 2 configuration is available.");
    }
}

// The mouse: which button SolveSpace thinks is held, and where the pointer was.
static struct {
    WindowImplRiscos   *under = NULL;       // the pointer is over this window
    WindowImplRiscos   *heldWindow = NULL;  // a button went down in this one
    MouseEvent::Button  held = MouseEvent::Button::NONE;
    bool                menuPending = false;    // Menu is down and hasn't moved yet
    int                 pressX = 0, pressY = 0;
    int                 lastX = -1, lastY = -1;
    unsigned            lastClickTime = 0;
    int                 lastClickX = 0, lastClickY = 0;
    WindowImplRiscos   *lastClickWindow = NULL;
    bool                wheelValid = false;
    int                 wheel = 0;
    unsigned            wheelTime = 0;          // when the wheel last turned
} mouse;

// Quick frames while the view moves. Drawn in software, a big solid's
// outlines take most of each frame's time: a part of a few hundred thousand
// triangles took seconds a frame. While a button is held and the pointer
// moves, or the wheel has turned in the last DRAFT_WHEEL_CS, a window whose
// last whole frame took longer than DRAFT_SLOW_MS draws without them
// (renderDraft, render.h), and once the view stops, a whole frame again.
// The configuration page can turn this off (SS.quickDrawing). For tests,
// SolveSpace$Draft: "0" never (and outlines not chosen on the CPU either),
// "1" whatever the frames take.
static const double   DRAFT_SLOW_MS = 150.0;
static const unsigned DRAFT_WHEEL_CS = 40;
static int draftSetting = -1;       // -1: read SolveSpace$Draft first
static void ReadDraftSetting() {
    if(draftSetting >= 0) return;
    std::string v = ReadVariable("SolveSpace$Draft");
    draftSetting = v.empty() ? 2 : (v[0] == '0' ? 0 : 1);
}

//-----------------------------------------------------------------------------
// A writable icon that has just been given the caret
//-----------------------------------------------------------------------------

// The Wimp puts what is typed into a writable icon itself, at the caret, so a
// box that opens holding the old value would have the new one added to its
// end. While a field is "fresh" (nothing done to it since it opened) the
// first characters typed replace the old text instead, as they do in
// SolveSpace elsewhere; moving the caret or deleting first edits the old text.
static struct {
    bool        active = false;
    int         window = 0, icon = 0;
    char       *buffer = NULL;
    size_t      size = 0;
    std::string original;
    size_t      keep = 0;           // this much of the start always stays
} fresh;

static void FreshStart(int window, int icon, char *buffer, size_t size, size_t keep) {
    fresh.original = TextFromWimp(buffer, size);
    fresh.active = fresh.original.size() > keep;
    fresh.window = window;
    fresh.icon   = icon;
    fresh.buffer = buffer;
    fresh.size   = size;
    fresh.keep   = keep;
}

static void FreshStop(int window) {
    if(fresh.window == window) fresh.active = false;
}

static void FreshCheck() {
    if(!fresh.active) return;
    int caret[6] = {};
    _kernel_swi_regs r = {};
    r.r[1] = Addr(caret);
    if(Swi(Wimp_GetCaretPosition, &r) != NULL ||
       caret[0] != fresh.window || caret[1] != fresh.icon) {
        fresh.active = false;
        return;
    }
    std::string text = TextFromWimp(fresh.buffer, fresh.size);
    size_t was = fresh.original.size();
    if(text == fresh.original) {
        // Nothing typed yet. Once the caret has been moved, it's an edit.
        if(caret[5] != (int)was) fresh.active = false;
        return;
    }
    fresh.active = false;
    if(text.size() <= was || text.compare(0, was, fresh.original) != 0 ||
       caret[5] != (int)text.size()) {
        return;
    }
    std::string typed = fresh.original.substr(0, fresh.keep) + text.substr(was);
    CopyText(fresh.buffer, fresh.size, typed);

    int state[4] = { fresh.window, fresh.icon, 0, 0 };
    r.r[1] = Addr(state);
    Swi(Wimp_SetIconState, &r);
    r.r[0] = fresh.window;
    r.r[1] = fresh.icon;
    r.r[2] = -1;
    r.r[3] = -1;
    r.r[4] = -1;
    r.r[5] = (int)typed.size();
    Swi(Wimp_SetCaretPosition, &r);
}

class WindowImplRiscos;
static void TooltipSet(WindowImplRiscos *owner, const std::string &text);
static void TooltipHide();

class WindowImplRiscos final : public Window {
public:
    Kind        kind;
    int         handle = 0;
    bool        visible = false;
    char        title[256];

    EGLSurface  surface = EGL_NO_SURFACE;
    EGLContext  context = EGL_NO_CONTEXT;
    bool        needsRender = false;
    bool        changed = false;        // SolveSpace asked for this frame
    int         extraFrames = 0;        // frames still to draw after opening
    int         renderedWidth = 0, renderedHeight = 0;     // pixels

    double      minWidth = 0, minHeight = 0;               // logical pixels
    int         area[4] = { 0, 0, 0, 0 };                  // visible area, OS units
    bool        haveArea = false;

    // The scroll bar (the property browser's): SolveSpace's units, and the
    // work area height that makes the Wimp's slider the right length.
    bool        hasScrollbar;
    double      sbMin = 0, sbMax = 0, sbPage = 0, sbPos = 0;
    int         extentHeight = 0, scrollY = 0;

    // The editor overlay: a window with one writable icon, opened as a menu.
    int         editor = 0;
    bool        editorVisible = false;
    char        editorText[256];

    std::shared_ptr<MenuBarImplRiscos> menuBar;

    WindowImplRiscos(Kind kind) : kind(kind), hasScrollbar(kind == Kind::TOOL) {
        strcpy(title, "SolveSpace");
        editorText[0] = 0;
        windows.push_back(this);
    }

    ~WindowImplRiscos() {
        windows.erase(std::remove(windows.begin(), windows.end(), this), windows.end());
        if(mouse.under == this) mouse.under = NULL;
        if(mouse.heldWindow == this) {
            mouse.heldWindow = NULL;
            mouse.held = MouseEvent::Button::NONE;
            mouse.menuPending = false;
        }
        if(mouse.lastClickWindow == this) mouse.lastClickWindow = NULL;
        if(focusWindow == this) focusWindow = NULL;
        DestroyEditor();
        if(eglDisplay != EGL_NO_DISPLAY) {
            if(context != EGL_NO_CONTEXT && eglGetCurrentContext() == context) {
                eglMakeCurrent(eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            }
            if(context != EGL_NO_CONTEXT) eglDestroyContext(eglDisplay, context);
            if(surface != EGL_NO_SURFACE) eglDestroySurface(eglDisplay, surface);
        }
        if(handle != 0) {
            int block[1] = { handle };
            _kernel_swi_regs r = {};
            r.r[1] = Addr(block);
            Swi(Wimp_DeleteWindow, &r);
        }
    }

    // One logical pixel is this many screen pixels: 2 on a high resolution
    // (EX0 EY0) desktop, so that text and icons stay the size they are elsewhere.
    static int PixelRatio() {
        return (xEig == 0 && yEig == 0) ? 2 : 1;
    }

    double GetPixelDensity() override { return 96.0 * PixelRatio(); }
    double GetDevicePixelRatio() override { return PixelRatio(); }

    bool IsVisible() override { return visible; }

    void DefaultArea() {
        int margin = 48, top = screenHeight - 160, bottom = 200;
        int minW = ((int)minWidth * PixelRatio()) << xEig;
        int minH = ((int)minHeight * PixelRatio()) << yEig;
        int toolWidth = std::max(820, ((370 * PixelRatio()) << xEig) + 80);
        if(kind == Kind::TOOL) {
            area[2] = screenWidth - margin;
            area[0] = area[2] - toolWidth;
        } else {
            area[0] = margin;
            area[2] = std::max(area[0] + minW, screenWidth - toolWidth - 3 * margin);
        }
        area[3] = top;
        area[1] = std::min(bottom, top - minH);
        haveArea = true;
    }

    void CreateHandle() {
        int block[22] = {};
        if(!haveArea) DefaultArea();
        block[0] = area[0]; block[1] = area[1];
        block[2] = area[2]; block[3] = area[3];
        block[6] = -1;                          // on top
        // New-format flags; moveable; back, close, title, toggle size and
        // adjust size icons. The property browser also has a vertical scroll
        // bar, and may be made taller than its work area (bit 15): the work
        // area follows in OnOpenRequest.
        block[7] = (int)(hasScrollbar ? 0xBF008002u : 0xAF000002u);
        // Title text black on grey, work area black on light grey, the
        // scroll bar colours, and cream for a title bar with the input focus.
        block[8] = 7 | (2 << 8) | (7 << 16) | (1 << 24);
        block[9] = 3 | (1 << 8) | (12 << 16);
        block[10] = 0;                          // the work area
        block[11] = -16384;
        block[12] = 16384;
        block[13] = 0;
        block[14] = 0x07000119;                 // title: text, centred, indirected
        block[15] = 3 << 12;                    // tell us about clicks
        block[16] = 1;                          // the Wimp's sprites
        int minW = std::min(0xFFFF, ((int)minWidth * PixelRatio()) << xEig);
        int minH = std::min(0xFFFF, ((int)minHeight * PixelRatio()) << yEig);
        block[17] = minW | (minH << 16);
        block[18] = Addr(title);
        block[19] = -1;
        block[20] = sizeof(title);
        block[21] = 0;                          // no icons

        _kernel_swi_regs r = {};
        r.r[1] = Addr(block);
        _kernel_oserror *error = Swi(Wimp_CreateWindow, &r);
        if(error != NULL) FatalError(error->errmess);
        handle = r.r[0];
        extentHeight = 16384;
    }

    void OpenAt(int behind) {
        int open[8] = { handle, area[0], area[1], area[2], area[3], 0, scrollY, behind };
        _kernel_swi_regs r = {};
        r.r[1] = Addr(open);
        Swi(Wimp_OpenWindow, &r);
        // The Wimp may have moved it to fit the screen.
        memcpy(area, &open[1], sizeof(area));
        scrollY = open[6];
    }

    void CreateSurface() {
        InitEgl();
        surface = eglCreateWindowSurface(eglDisplay, eglConfig, (EGLNativeWindowType)handle, NULL);
        if(surface == EGL_NO_SURFACE) {
            FatalError(ssprintf("The OpenGL window could not be made (EGL error &%X).",
                                (unsigned)eglGetError()));
        }
        static const EGLint contextAttributes[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
        eglBindAPI(EGL_OPENGL_ES_API);
        context = eglCreateContext(eglDisplay, eglConfig, EGL_NO_CONTEXT, contextAttributes);
        if(context == EGL_NO_CONTEXT) {
            FatalError(ssprintf("OpenGL ES 2 is not available (EGL error &%X).",
                                (unsigned)eglGetError()));
        }
    }

    void SetVisible(bool value) override {
        if(value) {
            if(handle == 0) CreateHandle();
            OpenAt(-1);
            if(surface == EGL_NO_SURFACE) CreateSurface();
            visible = true;
            if(hasScrollbar) ApplyScrollbar();
            // On a Pi the first frame of a new window came out black: draw a
            // few, across polls.
            extraFrames = 3;
            Invalidate();
        } else if(visible) {
            HideEditor();
            int block[1] = { handle };
            _kernel_swi_regs r = {};
            r.r[1] = Addr(block);
            Swi(Wimp_CloseWindow, &r);
            visible = false;
            if(mouse.under == this) mouse.under = NULL;
        }
    }

    void Focus() override {
        if(!visible) return;
        focusWindow = this;
        _kernel_swi_regs r = {};
        r.r[0] = handle;
        r.r[1] = -1;                 // no icon
        r.r[2] = 0;
        r.r[3] = 0;
        r.r[4] = 1 << 25;            // an invisible caret
        r.r[5] = 0;
        Swi(Wimp_SetCaretPosition, &r);
    }

    bool IsFullScreen() override { return false; }
    void SetFullScreen(bool fullScreen) override {
        // The desktop has no full screen windows; Toggle Size is the nearest thing.
    }

    void SetTitle(const std::string &text) override {
        std::string latin1 = WimpText(text);
        if(latin1 == title) return;
        CopyText(title, sizeof(title), latin1);
        if(handle != 0 && visible) {
            _kernel_swi_regs r = {};
            r.r[0] = handle;
            r.r[1] = TASK_WORD;
            r.r[2] = 3;              // just the title bar
            Swi(Wimp_ForceRedraw, &r);
        }
    }

    void SetMenuBar(MenuBarRef newMenuBar) override {
        menuBar = std::static_pointer_cast<MenuBarImplRiscos>(newMenuBar);
    }

    // The size SolveSpace draws at is the EGL surface's, which follows the
    // window's size one frame late (see Render).
    void SurfaceSize(int *width, int *height) {
        EGLint w = 0, h = 0;
        if(surface != EGL_NO_SURFACE &&
           eglQuerySurface(eglDisplay, surface, EGL_WIDTH, &w) &&
           eglQuerySurface(eglDisplay, surface, EGL_HEIGHT, &h) && w > 0 && h > 0) {
            *width = w;
            *height = h;
        } else {
            if(!haveArea) DefaultArea();
            *width  = (area[2] - area[0]) >> xEig;
            *height = (area[3] - area[1]) >> yEig;
        }
    }

    void GetContentSize(double *width, double *height) override {
        int w, h;
        SurfaceSize(&w, &h);
        *width  = (double)w / PixelRatio();
        *height = (double)h / PixelRatio();
    }

    void SetMinContentSize(double width, double height) override {
        minWidth  = width;
        minHeight = height;
    }

    void FreezePosition(SettingsRef settings, const std::string &key) override {
        if(!haveArea) return;
        settings->FreezeInt(key + "_Left",   (uint32_t)area[0]);
        settings->FreezeInt(key + "_Bottom", (uint32_t)area[1]);
        settings->FreezeInt(key + "_Right",  (uint32_t)area[2]);
        settings->FreezeInt(key + "_Top",    (uint32_t)area[3]);
    }

    void ThawPosition(SettingsRef settings, const std::string &key) override {
        int left   = (int)settings->ThawInt(key + "_Left",   0);
        int bottom = (int)settings->ThawInt(key + "_Bottom", 0);
        int right  = (int)settings->ThawInt(key + "_Right",  0);
        int top    = (int)settings->ThawInt(key + "_Top",    0);
        if(right - left < 64 || top - bottom < 64) return;
        if(left >= screenWidth - 64 || top > screenHeight || top < 64) return;
        area[0] = left; area[1] = bottom; area[2] = right; area[3] = top;
        haveArea = true;
        if(visible) OpenAt(-1);
    }

    void SetCursor(Cursor cursor) override {}
    void SetTooltip(const std::string &text, double x, double y,
                    double width, double height) override {
        TooltipSet(this, text);
    }

    //-------------------------------------------------------------------------
    // The editor overlay
    //-------------------------------------------------------------------------

    void DestroyEditor() {
        if(editorVisible) {
            CloseWimpMenu();
            editorVisible = false;
        }
        if(editor != 0) {
            FreshStop(editor);
            int block[1] = { editor };
            _kernel_swi_regs r = {};
            r.r[1] = Addr(block);
            Swi(Wimp_DeleteWindow, &r);
            editor = 0;
        }
    }

    bool IsEditorVisible() override { return editorVisible; }

    void ShowEditor(double x, double y, double fontHeight, double minWidth,
                    bool isMonospace, const std::string &text) override {
        if(!visible) return;
        DestroyEditor();
        CopyText(editorText, sizeof(editorText), WimpText(text));

        // Sizes in OS units. Desktop text is 16 OS units a character and 32
        // high; leave room for the icon's border. (x, y) is the left end of
        // the text's baseline.
        int ratio = PixelRatio();
        int width = std::max(((int)minWidth * ratio) << xEig, (int)strlen(editorText) * 16 + 64);
        width = std::max(width, 160);
        int height = 52;
        int left = area[0] + (((int)x * ratio) << xEig) - 12;
        int top  = area[3] - (((int)(y - fontHeight) * ratio) << yEig) + 12;

        int block[22 + 8] = {};
        block[0] = left;        block[1] = top - height;
        block[2] = left + width; block[3] = top;
        block[6] = -1;
        block[7] = (int)0x80000002u;            // no furniture at all
        block[8] = 7 | (2 << 8) | (7 << 16) | (0 << 24);
        block[9] = 3 | (1 << 8) | (12 << 16);
        block[10] = 0;          block[11] = -height;
        block[12] = width;      block[13] = 0;
        block[14] = 0;
        block[15] = 0;
        block[16] = 1;
        block[21] = 1;                          // one icon: the writable field
        int *icon = &block[22];
        icon[0] = 0;            icon[1] = -height;
        icon[2] = width;        icon[3] = 0;
        icon[4] = 0x0700F135;                   // text, border, filled, indirected, writable
        icon[5] = Addr(editorText);
        icon[6] = -1;
        icon[7] = sizeof(editorText);

        _kernel_swi_regs r = {};
        r.r[1] = Addr(block);
        if(Swi(Wimp_CreateWindow, &r) != NULL) return;
        editor = r.r[0];

        // Opened as a menu: a click anywhere else, or Escape, closes it.
        wimpMenu.open = false;
        wimpMenu.root = NULL;
        r.r[1] = editor;
        r.r[2] = left;
        r.r[3] = top;
        Swi(Wimp_CreateMenu, &r);
        editorVisible = true;

        r.r[0] = editor;
        r.r[1] = 0;                             // the icon
        r.r[2] = -1;
        r.r[3] = -1;
        r.r[4] = -1;                            // work the position out from
        r.r[5] = (int)strlen(editorText);       // this index into the text
        Swi(Wimp_SetCaretPosition, &r);
        FreshStart(editor, 0, editorText, sizeof(editorText), 0);
    }

    void HideEditor() override {
        if(!editorVisible) return;
        DestroyEditor();
        Focus();
    }

    //-------------------------------------------------------------------------
    // The scroll bar
    //-------------------------------------------------------------------------

    void SetScrollbarVisible(bool value) override {
        // A Wimp window keeps its scroll bar; with nothing to scroll the
        // slider fills it.
    }

    // Sets the work area and scroll offset so that the Wimp's slider shows
    // SolveSpace's range, page size and position.
    void ApplyScrollbar() {
        if(!hasScrollbar || handle == 0) return;

        int visibleHeight = area[3] - area[1];
        double range = sbMax - sbMin;
        int newExtent = visibleHeight, newScroll = 0;
        if(sbPage > 0 && range > sbPage) {
            double extent = visibleHeight * range / sbPage;
            if(extent > 1000000.0) extent = 1000000.0;
            newExtent = ((int)extent + 3) & ~3;
            double fraction = (sbPos - sbMin) / range;
            if(fraction < 0) fraction = 0;
            newScroll = -(((int)(fraction * newExtent)) & ~3);
            if(newScroll < -(newExtent - visibleHeight)) newScroll = -(newExtent - visibleHeight);
            if(newScroll > 0) newScroll = 0;
        }
        if(newExtent < visibleHeight) newExtent = visibleHeight;

        if(newExtent != extentHeight) {
            int box[4] = { 0, -newExtent, 16384, 0 };
            _kernel_swi_regs r = {};
            r.r[0] = handle;
            r.r[1] = Addr(box);
            Swi(Wimp_SetExtent, &r);
            extentHeight = newExtent;
            // The bar is only redrawn when the window is opened again.
            if(visible) {
                scrollY = newScroll;
                OpenAt(BehindHandle());
            }
        } else if(newScroll != scrollY && visible) {
            scrollY = newScroll;
            OpenAt(BehindHandle());
        }
    }

    // The window this one is behind, to reopen it without changing its depth.
    int BehindHandle() {
        int state[9] = { handle };
        _kernel_swi_regs r = {};
        r.r[1] = Addr(state);
        if(Swi(Wimp_GetWindowState, &r) != NULL) return -1;
        return state[7];
    }

    void ConfigureScrollbar(double min, double max, double pageSize) override {
        if(min == sbMin && max == sbMax && pageSize == sbPage) return;
        sbMin = min;
        sbMax = max;
        sbPage = pageSize;
        ApplyScrollbar();
    }

    double GetScrollbarPosition() override { return sbPos; }

    void SetScrollbarPosition(double pos) override {
        if(pos == sbPos) return;
        sbPos = pos;
        ApplyScrollbar();
    }

    //-------------------------------------------------------------------------
    // Drawing
    //-------------------------------------------------------------------------

    void Invalidate() override { needsRender = changed = true; }

    double   lastWholeMs = 0;       // how long the last whole frame took
    bool     draftShown = false;    // the last frame was a quick one

    // Is the view of this window being moved: a button held and dragged in
    // it, or the wheel turned a moment ago?
    bool ViewMoving() const {
        if(mouse.heldWindow == this && mouse.held != MouseEvent::Button::NONE &&
           !mouse.menuPending) return true;
        return mouse.under == this && mouse.wheelValid &&
               (int)(NowCs() - mouse.wheelTime) < (int)DRAFT_WHEEL_CS;
    }

    bool WantDraft() const {
        ReadDraftSetting();
        if(draftSetting == 0 || !ViewMoving()) return false;
        if(draftSetting == 1) return true;
        // The configuration page's choice: quick, or always accurate.
        return SS.quickDrawing && lastWholeMs > DRAFT_SLOW_MS;
    }

    void Render() {
        bool wasChanged = changed;
        needsRender = changed = false;
        if(!visible || surface == EGL_NO_SURFACE || !onRender) return;

        if(!eglMakeCurrent(eglDisplay, surface, surface, context)) return;
        SurfaceSize(&renderedWidth, &renderedHeight);
        static int frameTimes = -1;
        if(frameTimes < 0) frameTimes = getenv("SOLVESPACE_FRAMETIME") != NULL;
        renderDraft = WantDraft();
        // The rough copies of big meshes are made only once frames are slow;
        // if a quick frame needs them and they weren't made, send the
        // drawing again (Group::Draw's display items are kept: this costs
        // the sending, not the model's regeneration).
        renderMakeDrafts = draftSetting == 1 ||
                           (draftSetting != 0 && SS.quickDrawing && lastWholeMs > DRAFT_SLOW_MS);
        if(renderDraft && renderDraftMissing) {
            renderDraftMissing = false;
            SS.GW.persistentDirty = true;
        }
        // Big outline lists are sent with only the outlines that show,
        // chosen on the CPU (no pixel changes; see gl3shader.cpp).
        renderChooseOutlines = draftSetting != 0;
        struct timespec t0, t1, t2;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        onRender();
        if(frameTimes) glFinish();
        clock_gettime(CLOCK_MONOTONIC, &t1);
        eglSwapBuffers(eglDisplay, surface);
        auto ms = [](const timespec &a, const timespec &b) {
            return (b.tv_sec - a.tv_sec) * 1000.0 + (b.tv_nsec - a.tv_nsec) / 1e6;
        };
        if(renderDraft) {
            draftShown = true;
        } else {
            draftShown = false;
            lastWholeMs = ms(t0, t1);
        }
        renderDraft = false;
        if(frameTimes) {
            clock_gettime(CLOCK_MONOTONIC, &t2);
            fprintf(stderr, "frame %dx%d%s: draw %.1f ms, swap %.1f ms\n", renderedWidth,
                    renderedHeight, draftShown ? " (quick)" : "", ms(t0, t1), ms(t1, t2));
        }

        // On the GPU, riscos-mesa (from 20.3.5-25) overlaps frames: a swap
        // shows the frame before the one just drawn. That suits a game, but
        // SolveSpace draws only when something changes, so its last frame
        // would wait for the next change: the toolbar's highlight was a
        // button behind. Draw the frame once more after each change.
        if(wasChanged && gpuPresent) needsRender = true;

        // After the window changes size, the swap shows the frame just drawn
        // and then resizes the surface: draw again at the new size.
        int width, height;
        SurfaceSize(&width, &height);
        if(width != renderedWidth || height != renderedHeight) needsRender = true;
        if(extraFrames > 0) {
            extraFrames--;
            needsRender = true;
        }
    }

    //-------------------------------------------------------------------------
    // Events
    //-------------------------------------------------------------------------

    MouseEvent MakeMouseEvent(MouseEvent::Type type, int x, int y) {
        MouseEvent event = {};
        event.type = type;
        event.x = (double)((x - area[0]) >> xEig) / PixelRatio();
        event.y = (double)((area[3] - y) >> yEig) / PixelRatio();
        event.shiftDown   = KeyDown(-1);
        event.controlDown = KeyDown(-2);
        event.button = MouseEvent::Button::NONE;
        return event;
    }

    void SendMouse(MouseEvent::Type type, MouseEvent::Button button, int x, int y) {
        if(!onMouseEvent) return;
        MouseEvent event = MakeMouseEvent(type, x, y);
        event.button = button;
        onMouseEvent(event);
    }

    void OnOpenRequest(int *block) {
        bool resized = (block[3] - block[1]) != (area[2] - area[0]) ||
                       (block[4] - block[2]) != (area[3] - area[1]);
        double newPos = sbPos;
        bool scrolled = false;

        if(hasScrollbar) {
            int visibleHeight = block[4] - block[2];
            if(visibleHeight > extentHeight) {
                // Dragged taller than the work area: the work area grows.
                int box[4] = { 0, -visibleHeight, 16384, 0 };
                _kernel_swi_regs r = {};
                r.r[0] = handle;
                r.r[1] = Addr(box);
                Swi(Wimp_SetExtent, &r);
                extentHeight = visibleHeight;
            }
            double range = sbMax - sbMin;
            if(!resized && block[6] != scrollY && sbPage > 0 && range > sbPage) {
                newPos = sbMin + (double)(-block[6]) / extentHeight * range;
                scrolled = true;
            }
        }

        _kernel_swi_regs r = {};
        r.r[1] = Addr(block);
        Swi(Wimp_OpenWindow, &r);
        memcpy(area, &block[1], sizeof(area));
        scrollY = block[6];
        haveArea = true;

        if(resized) {
            if(editorVisible) HideEditor();
            if(hasScrollbar) ApplyScrollbar();
            Invalidate();
        }
        if(scrolled && onScrollbarAdjusted) {
            onScrollbarAdjusted(newPos);
        }
    }

    void OnClick(const int *block) {
        int x = block[0], y = block[1], buttons = block[2];

        if(buttons & BTN_MENU) {
            // The main menu, unless this turns into a drag (see TrackPointer).
            mouse.heldWindow = this;
            mouse.held = MouseEvent::Button::MIDDLE;
            mouse.menuPending = true;
            mouse.pressX = x;
            mouse.pressY = y;
            return;
        }

        MouseEvent::Button button;
        if(buttons & BTN_SELECT)      button = MouseEvent::Button::LEFT;
        else if(buttons & BTN_ADJUST) button = MouseEvent::Button::RIGHT;
        else return;

        Focus();

        // The Wimp reports each press once; a second one soon after, in the
        // same place, is a double click.
        unsigned now = NowCs();
        bool isDouble = button == MouseEvent::Button::LEFT &&
            mouse.lastClickWindow == this && now - mouse.lastClickTime <= 50 &&
            abs(x - mouse.lastClickX) <= 16 && abs(y - mouse.lastClickY) <= 16;
        if(button == MouseEvent::Button::LEFT && !isDouble) {
            mouse.lastClickWindow = this;
            mouse.lastClickTime = now;
            mouse.lastClickX = x;
            mouse.lastClickY = y;
        } else {
            mouse.lastClickWindow = NULL;
        }

        mouse.heldWindow = this;
        mouse.held = button;
        mouse.menuPending = false;
        mouse.lastX = x;
        mouse.lastY = y;
        SendMouse(isDouble ? MouseEvent::Type::DBL_PRESS : MouseEvent::Type::PRESS, button, x, y);
    }

    void OpenMainMenu(int x, int y) {
        if(!menuBar) {
            // The property browser shares the main window's menu.
            for(WindowImplRiscos *other : windows) {
                if(other->menuBar) {
                    menuBar = other->menuBar;
                    break;
                }
            }
        }
        if(menuBar) menuBar->root->Open("SolveSpace", x - 64, y);
    }

    // Returns whether SolveSpace used the key.
    bool OnKey(int code) {
        KeyboardEvent event = {};
        event.type = KeyboardEvent::Type::PRESS;
        event.shiftDown   = KeyDown(-1);
        event.controlDown = KeyDown(-2);

        if(code >= 0x180 && code <= 0x1FF) {
            // Function and cursor keys: bit 4 is Shift, bit 5 is Ctrl.
            int base = code & ~0x30;
            event.shiftDown   = (code & 0x10) != 0;
            event.controlDown = (code & 0x20) != 0;
            if(base >= 0x181 && base <= 0x189) {
                event.key = KeyboardEvent::Key::FUNCTION;
                event.num = base - 0x180;
            } else if(base == 0x1CA || base == 0x1CB) {
                event.key = KeyboardEvent::Key::FUNCTION;
                event.num = base - 0x1CA + 10;
            } else if(base == 0x18A) {
                event.key = KeyboardEvent::Key::CHARACTER;
                event.chr = '\t';
            } else {
                return false;        // F12 is the desktop's; the rest we don't use
            }
        } else if(code == 0x7F || code == 0x1B || code == 0x08) {
            event.key = KeyboardEvent::Key::CHARACTER;
            event.chr = (char32_t)code;
            event.controlDown = false;
        } else if(code >= 1 && code <= 26) {
            // Ctrl with a letter. (Backspace was taken above, and Tab has a
            // code of its own in the desktop; only Return is left.)
            if(code == 13) return false;
            event.key = KeyboardEvent::Key::CHARACTER;
            event.chr = (char32_t)('a' + code - 1);
            event.controlDown = true;
        } else if(code >= 32 && code < 0x100) {
            event.key = KeyboardEvent::Key::CHARACTER;
            if(isalpha(code) && code < 0x80) {
                event.chr = (char32_t)tolower(code);
                // A capital with Caps Lock off was typed with Shift, whatever
                // the keyboard scan says (keys can come from other programs).
                if(isupper(code) && !CapsLockOn()) event.shiftDown = true;
            } else {
                // SolveSpace's Shift+digit shortcuts, whichever symbol the
                // keyboard layout puts on the digit; other symbols as typed.
                static const char symbols[] = "!1\"2@2\xa3" "3#3$4%5^6&7*8(9)0";
                event.chr = (char32_t)code;
                bool wasDigit = false;
                if(event.shiftDown) {
                    for(size_t i = 0; symbols[i] != 0; i += 2) {
                        if((unsigned char)symbols[i] == code) {
                            event.chr = (char32_t)symbols[i + 1];
                            wasDigit = true;
                            break;
                        }
                    }
                }
                if(!wasDigit) event.shiftDown = false;
            }
        } else {
            return false;
        }

        if(onKeyboardEvent) return onKeyboardEvent(event);
        return false;
    }
};

// A dialogue took the caret and has gone: give it back to the window that had it.
static void RestoreFocus() {
    if(focusWindow != NULL) focusWindow->Focus();
}

WindowRef CreateWindow(Window::Kind kind, WindowRef parentWindow) {
    return std::make_shared<WindowImplRiscos>(kind);
}

static WindowImplRiscos *FindWindow(int handle) {
    for(WindowImplRiscos *window : windows) {
        if(window->handle == handle && handle != 0) return window;
    }
    return NULL;
}

static WindowImplRiscos *FindEditorOwner(int handle) {
    for(WindowImplRiscos *window : windows) {
        if(window->editor == handle && handle != 0) return window;
    }
    return NULL;
}

static WindowImplRiscos *MainWindow() {
    for(WindowImplRiscos *window : windows) {
        if(window->kind == Window::Kind::TOPLEVEL) return window;
    }
    return NULL;
}

//-----------------------------------------------------------------------------
// Tool tips
//-----------------------------------------------------------------------------

// SolveSpace says what the pointer is over (a toolbar button, a button in
// the Property Browser). When the pointer has rested there for a moment a
// small window with the text opens below it; it goes when the pointer moves
// on, at a click and at a key.
static struct {
    WindowImplRiscos *owner = NULL;
    std::string       text;
    unsigned          since = 0;
    bool              dismissed = false;
    int               handle = 0;
    char              buffer[160];
} tooltip;

static const unsigned TOOLTIP_DELAY_CS = 60;

static void TooltipHide() {
    if(tooltip.handle == 0) return;
    int block[1] = { tooltip.handle };
    _kernel_swi_regs r = {};
    r.r[1] = Addr(block);
    Swi(Wimp_DeleteWindow, &r);
    tooltip.handle = 0;
}

// A click or a key: put it away until the pointer is over something else.
static void TooltipDismiss() {
    TooltipHide();
    tooltip.dismissed = true;
}

static void TooltipSet(WindowImplRiscos *owner, const std::string &text) {
    if(text.empty()) {
        if(tooltip.owner != owner) return;
        TooltipHide();
        tooltip.owner = NULL;
        tooltip.text.clear();
        return;
    }
    if(tooltip.owner == owner && tooltip.text == text) return;
    TooltipHide();
    tooltip.owner = owner;
    tooltip.text  = text;
    tooltip.since = NowCs();
    tooltip.dismissed = false;
}

static void TooltipShow(int x, int y) {
    std::string text = WimpText(tooltip.text);
    for(char &c : text) {
        if((unsigned char)c < 32) c = ' ';
    }
    CopyText(tooltip.buffer, sizeof(tooltip.buffer), text);

    // Desktop text is 16 OS units a character. Below and right of the
    // pointer, so the pointer isn't over it; kept on the screen.
    int width  = (int)strlen(tooltip.buffer) * 16 + 32;
    int height = 48;
    int left = x + 16;
    int top  = y - 64;
    if(left + width > screenWidth) left = screenWidth - width;
    if(left < 0) left = 0;
    if(top - height < 0) top = y + 32 + height;

    int block[22 + 8] = {};
    block[0] = left;         block[1] = top - height;
    block[2] = left + width; block[3] = top;
    block[6] = -1;
    block[7] = (int)0x80000012u;            // no furniture; the Wimp redraws it
    block[8] = 7 | (2 << 8) | (7 << 16) | (12 << 24);       // black on cream
    block[9] = 3 | (1 << 8) | (12 << 16);
    block[10] = 0;           block[11] = -height;
    block[12] = width;       block[13] = 0;
    block[16] = 1;
    block[21] = 1;
    int *icon = &block[22];
    icon[0] = 0;             icon[1] = -height;
    icon[2] = width;         icon[3] = 0;
    icon[4] = (int)0xC700013Du;             // text, border, centred, filled, indirected
    icon[5] = Addr(tooltip.buffer);
    icon[6] = -1;
    icon[7] = sizeof(tooltip.buffer);

    _kernel_swi_regs r = {};
    r.r[1] = Addr(block);
    if(Swi(Wimp_CreateWindow, &r) != NULL) return;
    tooltip.handle = r.r[0];
    int open[8] = { tooltip.handle, block[0], block[1], block[2], block[3], 0, 0, -1 };
    r.r[1] = Addr(open);
    Swi(Wimp_OpenWindow, &r);
}

// On null events, after the pointer has been followed.
static void TooltipTick() {
    if(tooltip.owner == NULL) return;
    bool quiet = mouse.under == tooltip.owner && mouse.heldWindow == NULL &&
                 modalDepth == 0 && !wimpMenu.open && !tooltip.owner->editorVisible;
    if(!quiet) {
        TooltipHide();
        if(mouse.under != tooltip.owner) {
            tooltip.owner = NULL;
            tooltip.text.clear();
        }
        return;
    }
    if(tooltip.handle != 0 || tooltip.dismissed) return;
    if((int)(NowCs() - tooltip.since) < (int)TOOLTIP_DELAY_CS) return;
    TooltipShow(mouse.lastX, mouse.lastY);
}

// Follows the pointer on null events: movement, button releases, the Menu
// button's click-or-drag, and the scroll wheel.
static void TrackPointer() {
    int pointer[5] = {};
    _kernel_swi_regs r = {};
    r.r[1] = Addr(pointer);
    if(Swi(Wimp_GetPointerInfo, &r) != NULL) return;
    int x = pointer[0], y = pointer[1], buttons = pointer[2];
    bool moved = x != mouse.lastX || y != mouse.lastY;

    if(mouse.heldWindow != NULL && mouse.held != MouseEvent::Button::NONE) {
        WindowImplRiscos *window = mouse.heldWindow;
        int bit = mouse.held == MouseEvent::Button::LEFT   ? BTN_SELECT :
                  mouse.held == MouseEvent::Button::MIDDLE ? BTN_MENU   : BTN_ADJUST;
        bool down = (buttons & bit) != 0;

        if(mouse.menuPending) {
            if(down && (abs(x - mouse.pressX) > 8 || abs(y - mouse.pressY) > 8)) {
                // It's a drag: SolveSpace's middle button.
                mouse.menuPending = false;
                window->Focus();
                window->SendMouse(MouseEvent::Type::PRESS, MouseEvent::Button::MIDDLE,
                                  mouse.pressX, mouse.pressY);
            } else if(!down) {
                mouse.menuPending = false;
                mouse.held = MouseEvent::Button::NONE;
                mouse.heldWindow = NULL;
                window->OpenMainMenu(x, y);
                return;
            } else {
                return;
            }
        }

        // SendMouse can end up deleting or hiding things; look the window up
        // again before each use.
        if(moved && mouse.heldWindow == window) {
            mouse.lastX = x;
            mouse.lastY = y;
            window->SendMouse(MouseEvent::Type::MOTION, mouse.held, x, y);
        }
        if(!down && mouse.heldWindow == window) {
            MouseEvent::Button button = mouse.held;
            mouse.held = MouseEvent::Button::NONE;
            mouse.heldWindow = NULL;
            window->SendMouse(MouseEvent::Type::RELEASE, button, x, y);
        }
    } else if(mouse.under != NULL && modalDepth == 0 && moved) {
        mouse.lastX = x;
        mouse.lastY = y;
        mouse.under->SendMouse(MouseEvent::Type::MOTION, MouseEvent::Button::NONE, x, y);
    }

    // The scroll wheel: OS_Pointer 2 gives its running count, up positive.
    r.r[0] = 2;
    if(Swi(OS_Pointer, &r) == NULL) {
        int delta = r.r[1] - mouse.wheel;
        mouse.wheel = r.r[1];
        if(!mouse.wheelValid) {
            mouse.wheelValid = true;
        } else if(delta != 0 && delta >= -64 && delta <= 64 &&
                  mouse.under != NULL && modalDepth == 0 && mouse.under->onMouseEvent) {
            mouse.wheelTime = NowCs();
            MouseEvent event = mouse.under->MakeMouseEvent(MouseEvent::Type::SCROLL_VERT, x, y);
            event.scrollDelta = delta;
            mouse.under->onMouseEvent(event);
        }
    }
}

//-----------------------------------------------------------------------------
// 3DConnexion support: none
//-----------------------------------------------------------------------------

void Open3DConnexion() {}
void Close3DConnexion() {}
void Request3DConnexionEventsForWindow(WindowRef window) {}

//-----------------------------------------------------------------------------
// Modal windows: the file dialogues, and message boxes too long for the
// Wimp's error box. While one is open the main windows ignore input.
//-----------------------------------------------------------------------------

class ModalWindow {
public:
    int handle = 0;

    virtual ~ModalWindow() {}
    virtual void OnClick(const int *block) = 0;
    virtual bool OnKey(int code) = 0;           // whether the key was used
    virtual void OnCloseRequest() = 0;
    virtual void OnDragEnd() {}
    virtual bool OnMessage(int *message) { return false; }
};

static ModalWindow *activeModal = NULL;

static void DefineIcon(int *icon, int x0, int y0, int x1, int y1, int flags,
                       const char *text, const char *validation, int size) {
    icon[0] = x0; icon[1] = y0; icon[2] = x1; icon[3] = y1;
    icon[4] = flags;
    icon[5] = Addr(text);
    icon[6] = validation != NULL ? Addr(validation) : -1;
    icon[7] = size;
}

// Creates a dialogue window (moveable, with back, close and title icons) in
// the middle of the screen, opens it, and gives it the input focus.
static int OpenDialogueWindow(int width, int height, char *title, int titleSize,
                              std::vector<int> &icons, int caretIcon, int caretIndex) {
    std::vector<int> block(22 + icons.size(), 0);
    int left = (screenWidth - width) / 2, top = (screenHeight + height) / 2;
    block[0] = left;         block[1] = top - height;
    block[2] = left + width; block[3] = top;
    block[6] = -1;
    block[7] = (int)0x87000002u;
    block[8] = 7 | (2 << 8) | (7 << 16) | (1 << 24);
    block[9] = 3 | (1 << 8) | (12 << 16);
    block[10] = 0;           block[11] = -height;
    block[12] = width;       block[13] = 0;
    block[14] = 0x07000119;
    block[15] = 0;
    block[16] = 1;
    block[18] = Addr(title);
    block[19] = -1;
    block[20] = titleSize;
    block[21] = (int)(icons.size() / 8);
    std::copy(icons.begin(), icons.end(), block.begin() + 22);

    _kernel_swi_regs r = {};
    r.r[1] = Addr(block.data());
    if(Swi(Wimp_CreateWindow, &r) != NULL) return 0;
    int handle = r.r[0];

    int open[8] = { handle, block[0], block[1], block[2], block[3], 0, 0, -1 };
    r.r[1] = Addr(open);
    Swi(Wimp_OpenWindow, &r);

    r.r[0] = handle;
    r.r[1] = caretIcon;
    r.r[2] = caretIcon < 0 ? 0 : -1;
    r.r[3] = caretIcon < 0 ? 0 : -1;
    r.r[4] = caretIcon < 0 ? 1 << 25 : -1;      // invisible, or placed by index
    r.r[5] = caretIcon < 0 ? 0 : caretIndex;
    Swi(Wimp_SetCaretPosition, &r);
    return handle;
}

static void DeleteDialogueWindow(int handle) {
    int block[1] = { handle };
    _kernel_swi_regs r = {};
    r.r[1] = Addr(block);
    Swi(Wimp_DeleteWindow, &r);
}

//-----------------------------------------------------------------------------
// Message dialogues: Wimp_ReportError with our own buttons when the text
// fits in one (an error block holds 251 characters), else a window of ours
//-----------------------------------------------------------------------------

class LongMessageWindow final : public ModalWindow {
public:
    std::vector<std::string> lines, labels;
    char    title[64];
    size_t  defaultButton = 0;
    int     chosen = -1;            // the button clicked
    bool    done = false;

    // Breaks the text into lines of at most 72 characters, at spaces.
    void SetText(const std::string &text) {
        size_t pos = 0;
        while(pos <= text.size()) {
            size_t end = text.find('\n', pos);
            if(end == std::string::npos) end = text.size();
            std::string paragraph = text.substr(pos, end - pos);
            do {
                size_t take = paragraph.size();
                if(take > 72) {
                    take = paragraph.rfind(' ', 72);
                    if(take == std::string::npos || take == 0) take = 72;
                }
                lines.push_back(paragraph.substr(0, take));
                paragraph = paragraph.substr(std::min(paragraph.size(), take));
                if(!lines.back().empty() && !paragraph.empty() && paragraph[0] == ' ') {
                    paragraph = paragraph.substr(1);
                }
            } while(!paragraph.empty());
            pos = end + 1;
        }
        while(!lines.empty() && lines.back().empty()) lines.pop_back();
        if(lines.size() > 40) lines.resize(40);
    }

    int Run() {
        size_t widest = 30;
        for(auto &line : lines) widest = std::max(widest, line.size());
        int buttonsWidth = 32;
        for(auto &label : labels) buttonsWidth += std::max(168, (int)label.size() * 16 + 56) + 24;
        int width = std::max((int)widest * 16 + 64, buttonsWidth + 8);
        int height = 40 + (int)lines.size() * 40 + 24 + 60 + 28;

        std::vector<int> icons((lines.size() + labels.size()) * 8, 0);
        int y = -40;
        for(size_t i = 0; i < lines.size(); i++, y -= 40) {
            DefineIcon(&icons[i * 8], 32, y - 40, width - 32, y, 0x07000111,
                       lines[i].c_str(), NULL, (int)lines[i].size() + 1);
        }
        // The buttons, the default one at the right.
        int x = width - 32, bottom = -height + 28;
        for(size_t n = 0; n < labels.size(); n++) {
            size_t i = n == 0 ? defaultButton : n <= defaultButton ? n - 1 : n;
            int w = std::max(168, (int)labels[i].size() * 16 + 56);
            DefineIcon(&icons[(lines.size() + i) * 8], x - w, bottom, x, bottom + 60, 0x1700313D,
                       labels[i].c_str(), i == defaultButton ? "R6,3" : "R5,3",
                       (int)labels[i].size() + 1);
            x -= w + 24;
        }

        handle = OpenDialogueWindow(width, height, title, sizeof(title), icons, -1, 0);
        if(handle == 0) return -1;

        ModalWindow *previous = activeModal;
        activeModal = this;
        modalDepth++;
        RunUntil([&] { return done; });
        modalDepth--;
        activeModal = previous;
        DeleteDialogueWindow(handle);
        handle = 0;
        RestoreFocus();
        return chosen;
    }

    void OnClick(const int *block) override {
        int icon = block[4];
        if(!(block[2] & (BTN_SELECT | BTN_ADJUST))) return;
        if(icon >= (int)lines.size() && icon < (int)(lines.size() + labels.size())) {
            chosen = icon - (int)lines.size();
            done = true;
        }
    }

    bool OnKey(int code) override {
        if(code == 13) {
            chosen = (int)defaultButton;
            done = true;
            return true;
        }
        if(code == 27) {
            done = true;
            return true;
        }
        return false;
    }

    void OnCloseRequest() override { done = true; }
};


class MessageDialogImplRiscos final : public MessageDialog {
public:
    Type        type = Type::INFORMATION;
    std::string title = "SolveSpace";
    std::string message, description;
    std::vector<std::pair<std::string, Response>> buttons;
    size_t      defaultButton = 0;

    void SetType(Type newType) override { type = newType; }
    void SetTitle(std::string newTitle) override { title = PrepareTitle(newTitle); }
    void SetMessage(std::string newMessage) override { message = newMessage; }
    void SetDescription(std::string newDescription) override { description = newDescription; }

    static std::string PrepareTitle(const std::string &title) {
        return title.empty() ? "SolveSpace" : title;
    }

    void AddButton(std::string label, Response response, bool isDefault) override {
        std::string text;
        for(char c : label) {
            if(c == '&' || c == '_' || c == ',') continue;       // mnemonics; the list separator
            text += c;
        }
        if(isDefault) defaultButton = buttons.size();
        buttons.push_back({ text, response });
    }

    // What closing the box without choosing means: Cancel if there is one,
    // else No.
    Response Dismissed() {
        for(auto &button : buttons) {
            if(button.second == Response::CANCEL) return Response::CANCEL;
        }
        for(auto &button : buttons) {
            if(button.second == Response::NO) return Response::NO;
        }
        return buttons.size() == 1 ? buttons[0].second : Response::NONE;
    }

    Response RunLong(const std::string &text) {
        LongMessageWindow window;
        CopyText(window.title, sizeof(window.title), WimpText(title));
        window.SetText(text);
        for(auto &button : buttons) window.labels.push_back(WimpText(button.first));
        if(buttons.empty()) window.labels.push_back("OK");
        window.defaultButton = buttons.empty() ? 0 : defaultButton;
        int chosen = window.Run();
        if(buttons.empty()) return Response::OK;
        if(chosen >= 0 && (size_t)chosen < buttons.size()) return buttons[chosen].second;
        return Dismissed();
    }

    Response RunModal() override {
        struct { int number; char text[252]; } error = {};
        std::string text = message;
        if(!description.empty()) text += "\n\n" + description;
        std::string latin1 = ToLatin1(text);
        // Tidy the lines SolveSpace indents with spaces.
        while(!latin1.empty() && (latin1.back() == '\n' || latin1.back() == ' ')) latin1.pop_back();
        if(latin1.size() > 240 || std::count(latin1.begin(), latin1.end(), '\n') > 3) {
            return RunLong(latin1);
        }
        CopyText(error.text, sizeof(error.text), WimpText(text));

        // The default button goes first in the list: it's the one Return chooses.
        std::vector<size_t> order;
        if(!buttons.empty()) order.push_back(defaultButton);
        for(size_t i = 0; i < buttons.size(); i++) {
            if(i != defaultButton) order.push_back(i);
        }
        std::string names;
        for(size_t i : order) {
            if(!names.empty()) names += ",";
            names += WimpText(buttons[i].first);
        }

        int category = type == Type::INFORMATION ? 1 :
                       type == Type::QUESTION    ? 4 : 2;
        std::string wimpTitle = WimpText(title);
        _kernel_swi_regs r = {};
        r.r[0] = Addr(&error);
        // New-style box (bit 8) of this category (bits 9-11), with the title
        // as given (bit 4); an OK button only if we have none of our own.
        r.r[1] = (1 << 8) | (category << 9) | (1 << 4) | (buttons.empty() ? 1 : 0);
        r.r[2] = Addr(wimpTitle.c_str());
        r.r[3] = Addr("!solvespace");
        r.r[4] = 1;                  // the Wimp's sprites
        r.r[5] = buttons.empty() ? 0 : Addr(names.c_str());
        if(Swi(Wimp_ReportError, &r) != NULL) return Response::NONE;

        // 3, 4, 5... are our buttons, in the order listed.
        int choice = r.r[1];
        if(choice >= 3 && (size_t)(choice - 3) < order.size()) {
            return buttons[order[choice - 3]].second;
        }
        if(choice == 1) return Response::OK;
        return Dismissed();         // Escape, or the box was closed
    }
};

MessageDialogRef CreateMessageDialog(WindowRef parentWindow) {
    return std::make_shared<MessageDialogImplRiscos>();
}

//-----------------------------------------------------------------------------
// File dialogues
//-----------------------------------------------------------------------------

static int FiletypeForExtension(const std::string &extension) {
    static const struct { const char *extension; int filetype; } types[] = {
        { "png", 0xB60 }, { "svg", 0xAAD }, { "pdf", 0xADF }, { "dxf", 0xDEA },
        { "html", 0xFAF }, { "txt", 0xFFF }, { "csv", 0xDFE }, { "js", 0xF81 },
        { "eps", 0xFF5 }, { "ps", 0xFF5 }, { "ngc", 0xFFF },
    };
    for(auto &type : types) {
        if(extension == type.extension) return type.filetype;
    }
    return 0xFFD;                    // Data
}

class FileDialogImplRiscos final : public FileDialog, public ModalWindow {
public:
    enum { ICON_FILE = 0, ICON_NAME = 1, ICON_TYPE = 2, ICON_CANCEL = 3, ICON_OK = 4 };

    bool        isSave;
    std::string title;
    std::vector<FileFilter> filters;
    size_t      filterIndex = 0;
    std::string folder;              // RISC OS form, where the last file went
    Platform::Path filename;

    char        titleText[64];
    char        nameText[256];
    char        typeText[80];
    char        promptText[64];
    bool        done = false, accepted = false;
    int         saveRef = 0;         // my_ref of our Message_DataSave

    FileDialogImplRiscos(bool isSave) : isSave(isSave) {
        title = isSave ? "Save" : "Open";
        nameText[0] = typeText[0] = 0;
    }

    ~FileDialogImplRiscos() { Destroy(); }

    void SetTitle(std::string newTitle) override { title = newTitle; }

    void SetCurrentName(std::string name) override {
        filename = GetFilename().Parent().Join(name);
    }

    Platform::Path GetFilename() override { return filename; }
    void SetFilename(Platform::Path path) override { filename = path; }
    void SuggestFilename(Platform::Path path) override {
        filename = Platform::Path::From(path.FileStem());
    }

    void AddFilter(std::string name, std::vector<std::string> extensions) override {
        filters.push_back({ name, extensions });
    }

    void FreezeChoices(SettingsRef settings, const std::string &key) override {
        settings->FreezeString("Dialog_" + key + "_Folder", folder);
        settings->FreezeInt("Dialog_" + key + "_Filter", (uint32_t)filterIndex);
    }

    void ThawChoices(SettingsRef settings, const std::string &key) override {
        folder = settings->ThawString("Dialog_" + key + "_Folder", "");
        filterIndex = settings->ThawInt("Dialog_" + key + "_Filter", 0);
        if(filterIndex >= filters.size()) filterIndex = 0;
    }

    std::string CurrentExtension() {
        if(filterIndex < filters.size() && !filters[filterIndex].extensions.empty()) {
            return filters[filterIndex].extensions.front();
        }
        return "";
    }

    void UpdateTypeText() {
        std::string text;
        if(isSave && filterIndex < filters.size()) {
            text = filters[filterIndex].name;
            if(isSave && filters.size() > 1) text += "  (click to change)";
        }
        CopyText(typeText, sizeof(typeText), WimpText(text));
    }

    void SetIconText(int icon) {
        // Setting no flags makes the Wimp redraw the icon with its new text.
        int block[4] = { handle, icon, 0, 0 };
        _kernel_swi_regs r = {};
        r.r[1] = Addr(block);
        Swi(Wimp_SetIconState, &r);
    }

    // The name in the writable icon, in RISC OS form ("leaf/ext").
    void SetInitialName() {
        std::string leaf = filename.FileName();
        std::string directory;
        if(!filename.IsEmpty() && filename.IsAbsolute()) {
            std::string full = RiscosPathFromUnix(filename.raw);
            CopyText(nameText, sizeof(nameText), full);
            return;
        }
        if(isSave) {
            if(leaf.empty()) leaf = "untitled";
            Platform::Path leafPath = Platform::Path::From(leaf);
            if(leafPath.Extension().empty() && !CurrentExtension().empty()) {
                leaf += "." + CurrentExtension();
            }
            std::replace(leaf.begin(), leaf.end(), '.', '/');
            directory = folder;
        } else {
            leaf = "";
        }
        std::string full = directory.empty() || leaf.empty() ? leaf : directory + "." + leaf;
        CopyText(nameText, sizeof(nameText), full);
    }

    void Create() {
        const int width = 760, height = 280;
        std::vector<int> icons(8 * 5, 0);
        if(isSave) {
            // The file icon, to drag to a directory display. Sprite only,
            // indirected, with the button type that reports drags.
            DefineIcon(&icons[0], 32, -112, 100, -44, 0x0000611A, "file_xxx",
                       (const char *)(intptr_t)1, 9);
            DefineIcon(&icons[8], 124, -104, width - 32, -52, 0x0700F135,
                       nameText, "Pptr_write", sizeof(nameText));
        } else {
            strcpy(promptText, "Drag a file to this window, or type its full name:");
            DefineIcon(&icons[0], 32, -92, width - 32, -44, 0x07000111, promptText,
                       NULL, sizeof(promptText));
            DefineIcon(&icons[8], 32, -164, width - 32, -112, 0x0700F135,
                       nameText, "Pptr_write", sizeof(nameText));
        }
        // The kind of file. In a save box a click chooses the next kind.
        DefineIcon(&icons[16], 32, isSave ? -180 : -192, width - 32, isSave ? -132 : -176,
                   0x07000111 | (isSave ? 3 << 12 : 0), typeText, NULL, sizeof(typeText));
        DefineIcon(&icons[24], width - 400, -260, width - 232, -208, 0x1700313D,
                   "Cancel", "R5,3", 7);
        DefineIcon(&icons[32], width - 200, -264, width - 32, -204, 0x1700313D,
                   isSave ? "Save" : "Open", "R6,3", 5);

        CopyText(titleText, sizeof(titleText), WimpText(title));
        handle = OpenDialogueWindow(width, height, titleText, sizeof(titleText), icons,
                                    ICON_NAME, (int)strlen(nameText));
        // Typing replaces the leaf name; the directory stays.
        if(handle != 0) {
            std::string name = TextFromWimp(nameText, sizeof(nameText));
            size_t lastDot = name.rfind('.');
            FreshStart(handle, ICON_NAME, nameText, sizeof(nameText),
                       lastDot == std::string::npos ? 0 : lastDot + 1);
        }
    }

    void Destroy() {
        if(handle != 0) {
            FreshStop(handle);
            DeleteDialogueWindow(handle);
            handle = 0;
        }
        if(activeModal == this) activeModal = NULL;
    }

    static void Complain(const char *text) {
        struct { int number; char text[252]; } error = {};
        CopyText(error.text, sizeof(error.text), text);
        _kernel_swi_regs r = {};
        r.r[0] = Addr(&error);
        r.r[1] = 1 | (1 << 4);
        r.r[2] = Addr("SolveSpace");
        Swi(Wimp_ReportError, &r);
    }

    // The user's choice, as a full RISC OS pathname.
    void Accept(const std::string &riscosPath) {
        size_t lastDot = riscosPath.rfind('.');
        if(lastDot == std::string::npos || riscosPath.find_first_of(":$<&@%") == std::string::npos) {
            Complain(isSave ? "To save, drag the file icon to a directory display, "
                              "or type the file's full name."
                            : "Drag a file to the window, or type its full name.");
            return;
        }
        folder = riscosPath.substr(0, lastDot);

        // A name typed without its extension gets the kind's. Only the leaf
        // counts: the disc name can hold a dot of its own ("ePic.$").
        std::string unixPath = UnixPathFromRiscos(riscosPath);
        size_t slash = unixPath.rfind('/');
        std::string leaf = slash == std::string::npos ? unixPath : unixPath.substr(slash + 1);
        if(isSave && leaf.find('.') == std::string::npos && !CurrentExtension().empty()) {
            unixPath += "." + CurrentExtension();
        }
        filename = Platform::Path::From(unixPath);
        accepted = true;
        done = true;
    }

    void AcceptTyped() {
        Accept(TextFromWimp(nameText, sizeof(nameText)));
    }

    std::string LeafName() {
        std::string name = TextFromWimp(nameText, sizeof(nameText));
        size_t lastDot = name.rfind('.');
        std::string leaf = lastDot == std::string::npos ? name : name.substr(lastDot + 1);
        size_t colon = leaf.rfind(':');
        if(colon != std::string::npos) leaf = leaf.substr(colon + 1);
        return leaf.empty() ? "untitled" : leaf;
    }

    void NextFilter() {
        if(!isSave || filters.size() < 2) return;
        std::string oldExtension = CurrentExtension();
        filterIndex = (filterIndex + 1) % filters.size();
        UpdateTypeText();
        SetIconText(ICON_TYPE);

        // Change the name's extension to match ("part/stl" to "part/obj").
        std::string name = TextFromWimp(nameText, sizeof(nameText));
        size_t slash = name.rfind('/');
        size_t lastDot = name.rfind('.');
        if(slash != std::string::npos && (lastDot == std::string::npos || slash > lastDot)) {
            name = name.substr(0, slash);
        }
        if(!CurrentExtension().empty()) name += "/" + CurrentExtension();
        FreshStop(handle);
        CopyText(nameText, sizeof(nameText), name);
        SetIconText(ICON_NAME);
    }

    void StartDrag() {
        // A box the size of the file icon follows the pointer.
        int state[9] = { handle };
        _kernel_swi_regs r = {};
        r.r[1] = Addr(state);
        if(Swi(Wimp_GetWindowState, &r) != NULL) return;
        int originX = state[1] - state[5], originY = state[4] - state[6];

        int drag[10] = {};
        drag[0] = handle;
        drag[1] = 5;                            // a fixed size box
        drag[2] = originX + 32;  drag[3] = originY - 112;
        drag[4] = originX + 100; drag[5] = originY - 44;
        drag[6] = 0;             drag[7] = 0;   // it can go anywhere on screen
        drag[8] = screenWidth;   drag[9] = screenHeight;
        r.r[1] = Addr(drag);
        Swi(Wimp_DragBox, &r);
    }

    // The drag ended: offer the file to whatever is under the pointer.
    void OnDragEnd() override {
        int pointer[5] = {};
        _kernel_swi_regs r = {};
        r.r[1] = Addr(pointer);
        if(Swi(Wimp_GetPointerInfo, &r) != NULL) return;
        if(pointer[3] == handle) return;        // dropped back on the save box

        std::string leaf = LeafName();
        size_t slash = leaf.rfind('/');
        std::string extension = slash == std::string::npos ? "" : leaf.substr(slash + 1);

        int message[64] = {};
        CopyText((char *)&message[11], 200, leaf);
        message[0] = (44 + (int)strlen((char *)&message[11]) + 1 + 3) & ~3;
        message[3] = 0;                         // not a reply
        message[4] = MSG_DATASAVE;
        message[5] = pointer[3];                // window
        message[6] = pointer[4];                // icon
        message[7] = pointer[0];
        message[8] = pointer[1];
        message[9] = 0;                         // size: not known yet
        message[10] = FiletypeForExtension(extension);
        r.r[0] = EV_MESSAGE;
        r.r[1] = Addr(message);
        r.r[2] = pointer[3];
        r.r[3] = pointer[4];
        if(Swi(Wimp_SendMessage, &r) == NULL) saveRef = message[2];
    }

    // Returns whether the message was for this dialogue.
    bool OnMessage(int *message) override {
        if(message[4] == MSG_DATASAVEACK && isSave) {
            if(message[9] == -1) {
                Complain("The file can only be saved to a directory display.");
                return true;
            }
            Accept(TextFromWimp((char *)&message[11], 212));
            return true;
        }
        if(message[4] == MSG_DATALOAD && !isSave) {
            std::string path = TextFromWimp((char *)&message[11], 212);
            // Say we've taken it.
            message[3] = message[2];
            message[4] = MSG_DATALOADACK;
            _kernel_swi_regs r = {};
            r.r[0] = EV_MESSAGE;
            r.r[1] = Addr(message);
            r.r[2] = message[1];
            Swi(Wimp_SendMessage, &r);
            Accept(path);
            return true;
        }
        return false;
    }

    void OnClick(const int *block) override {
        int buttons = block[2], icon = block[4];
        if(icon == ICON_FILE && isSave && (buttons & (BTN_DRAG_SELECT | BTN_DRAG_ADJUST))) {
            StartDrag();
        } else if(icon == ICON_TYPE && (buttons & (BTN_SELECT | BTN_ADJUST))) {
            NextFilter();
        } else if(icon == ICON_CANCEL && (buttons & (BTN_SELECT | BTN_ADJUST))) {
            done = true;
        } else if(icon == ICON_OK && (buttons & (BTN_SELECT | BTN_ADJUST))) {
            AcceptTyped();
        }
    }

    void OnCloseRequest() override { done = true; }

    bool OnKey(int code) override {
        if(code == 13) {
            AcceptTyped();
            return true;
        }
        if(code == 27) {
            done = true;
            return true;
        }
        return false;
    }

    bool RunModal() override {
        if(activeModal != NULL) return false;   // one at a time

        done = accepted = false;
        if(filterIndex >= filters.size()) filterIndex = 0;
        // Open at the kind of file the name already has.
        std::string extension = filename.Extension();
        for(size_t i = 0; i < filters.size() && !extension.empty(); i++) {
            auto &extensions = filters[i].extensions;
            if(std::find(extensions.begin(), extensions.end(), extension) != extensions.end()) {
                filterIndex = i;
                break;
            }
        }
        UpdateTypeText();
        SetInitialName();
        Create();
        if(handle == 0) return false;

        if(wimpMenu.open) CloseWimpMenu();
        activeModal = this;
        modalDepth++;
        RunUntil([&] { return done; });
        modalDepth--;
        Destroy();
        RestoreFocus();
        return accepted;
    }
};

FileDialogRef CreateOpenFileDialog(WindowRef parentWindow) {
    return std::make_shared<FileDialogImplRiscos>(/*isSave=*/false);
}

FileDialogRef CreateSaveFileDialog(WindowRef parentWindow) {
    return std::make_shared<FileDialogImplRiscos>(/*isSave=*/true);
}

//-----------------------------------------------------------------------------
// The event loop
//-----------------------------------------------------------------------------

static std::shared_ptr<MenuImplRiscos> iconBarMenu;

static void RaiseMainWindow() {
    WindowImplRiscos *window = MainWindow();
    if(window != NULL) {
        window->SetVisible(true);
        window->Focus();
    }
}

static void CloseMainWindow() {
    WindowImplRiscos *window = MainWindow();
    if(window != NULL && window->onClose) {
        window->onClose();          // asks about unsaved work, then exits
    } else {
        quitRequested = true;
    }
}

// A file was dragged to one of our windows or to the icon bar icon.
static void LoadDroppedFile(int *message) {
    std::string riscosPath = TextFromWimp((char *)&message[11], 212);
    Platform::Path path = Platform::Path::From(UnixPathFromRiscos(riscosPath));
    // A sketch is opened. A STEP file or an STL mesh is linked into the
    // sketch that is open, as New Group > Link / Assemble would.
    bool link = IsStepFile(path) || path.HasExtension("stl");
    bool fcstd = path.HasExtension("fcstd");     // a FreeCAD sketch, imported
    if(!link && !fcstd && !path.HasExtension("slvs")) return;

    message[3] = message[2];
    message[4] = MSG_DATALOADACK;
    _kernel_swi_regs r = {};
    r.r[0] = EV_MESSAGE;
    r.r[1] = Addr(message);
    r.r[2] = message[1];
    Swi(Wimp_SendMessage, &r);

    RaiseMainWindow();
    if(link) {
        Group::MenuGroup(Command::GROUP_LINK, path);
    } else if(fcstd) {
        ImportFcstd(path);
        SS.GenerateAll(SolveSpaceUI::Generate::UNTIL_ACTIVE);
        SS.ScheduleShowTW();
    } else if(SS.OkayToStartNewFile()) {
        SS.Load(path);
    }
}

static void HandleMessage(int reason, int *message) {
    switch(message[4]) {
        case MSG_QUIT:
            // The desktop is closing down, or the Task Manager said Quit.
            SS.Exit();
            quitRequested = true;
            return;

        case MSG_PREQUIT:
            if(SS.unsaved && modalDepth == 0) {
                // Stop the shutdown and ask about the unsaved work.
                message[3] = message[2];
                _kernel_swi_regs r = {};
                r.r[0] = EV_MESSAGE_ACK;
                r.r[1] = Addr(message);
                r.r[2] = message[1];
                Swi(Wimp_SendMessage, &r);
                CloseMainWindow();
            }
            return;

        case MSG_MODECHANGE:
            ReadMode();
            for(WindowImplRiscos *window : windows) window->Invalidate();
            return;

        case MSG_MENUSDELETED: {
            WindowImplRiscos *owner = FindEditorOwner(message[5]);
            if(owner != NULL) {
                // The Wimp has closed it already.
                owner->editorVisible = false;
                owner->DestroyEditor();
            } else if(wimpMenu.open && message[5] == Addr(wimpMenu.block)) {
                wimpMenu.open = false;
            }
            return;
        }

        case MSG_DATASAVEACK:
        case MSG_DATALOAD:
            if(activeModal != NULL) {
                if(activeModal->OnMessage(message)) return;
            } else if(message[4] == MSG_DATALOAD && modalDepth == 0) {
                LoadDroppedFile(message);
            }
            return;
    }
}

static void SlicerNotRunning(int *message);

static void HandleEvent(int reason, int *block) {
    FreshCheck();
    if(reason == EV_CLICK || reason == EV_KEY) TooltipDismiss();
    switch(reason) {
        case EV_NULL:
            TrackPointer();
            TooltipTick();
            break;

        case EV_REDRAW: {
            // EGL plots the last frame; then draw a new one, because on the GPU
            // the part that was covered has been seen to stay black.
            WindowImplRiscos *exposed = FindWindow(block[0]);
            if(exposed != NULL) exposed->Invalidate();
            if(!eglRedrawWindowRISCOS(eglDisplay, block)) {
                // One of the windows that only have icons.
                _kernel_swi_regs r = {};
                r.r[1] = Addr(block);
                Swi(Wimp_RedrawWindow, &r);
                while(r.r[0] != 0) {
                    r.r[1] = Addr(block);
                    if(Swi(Wimp_GetRectangle, &r) != NULL) break;
                }
            }
            break;
        }

        case EV_OPEN: {
            WindowImplRiscos *window = FindWindow(block[0]);
            if(window != NULL) {
                window->OnOpenRequest(block);
            } else {
                _kernel_swi_regs r = {};
                r.r[1] = Addr(block);
                Swi(Wimp_OpenWindow, &r);
            }
            break;
        }

        case EV_CLOSE: {
            WindowImplRiscos *window = FindWindow(block[0]);
            if(activeModal != NULL && block[0] == activeModal->handle) {
                activeModal->OnCloseRequest();
            } else if(window != NULL && modalDepth == 0 && window->onClose) {
                window->onClose();
            }
            break;
        }

        case EV_PTR_LEAVE: {
            WindowImplRiscos *window = FindWindow(block[0]);
            if(window != NULL && mouse.under == window) {
                mouse.under = NULL;
                if(mouse.heldWindow == NULL && modalDepth == 0 && window->onMouseEvent) {
                    MouseEvent event = {};
                    event.type = MouseEvent::Type::LEAVE;
                    window->onMouseEvent(event);
                }
            }
            break;
        }

        case EV_PTR_ENTER:
            mouse.under = FindWindow(block[0]);
            mouse.lastX = mouse.lastY = -1;
            break;

        case EV_CLICK: {
            if(block[3] == -2 && block[4] == iconBarIcon) {
                if(block[2] & BTN_MENU) {
                    // An icon bar menu sits just above the bar.
                    if(!iconBarMenu) {
                        iconBarMenu = std::make_shared<MenuImplRiscos>();
                        iconBarMenu->AddItem("Quit", [] { CloseMainWindow(); }, false);
                    }
                    if(modalDepth == 0) iconBarMenu->Open("SolveSpace", block[0] - 64, 96 + 44);
                } else if(modalDepth == 0) {
                    RaiseMainWindow();
                }
                break;
            }
            if(activeModal != NULL && block[3] == activeModal->handle) {
                activeModal->OnClick(block);
                break;
            }
            WindowImplRiscos *window = FindWindow(block[3]);
            if(window != NULL && modalDepth == 0) window->OnClick(block);
            break;
        }

        case EV_DRAG_END:
            if(activeModal != NULL) activeModal->OnDragEnd();
            break;

        case EV_KEY: {
            int code = block[6];
            bool used = false;
            WindowImplRiscos *owner = FindEditorOwner(block[0]);
            if(activeModal != NULL && block[0] == activeModal->handle) {
                used = activeModal->OnKey(code);
            } else if(owner != NULL) {
                if(code == 13 && owner->editorVisible) {
                    used = true;
                    std::string text = FromLatin1(TextFromWimp(owner->editorText,
                                                               sizeof(owner->editorText)));
                    if(owner->onEditingDone) owner->onEditingDone(text);
                }
            } else {
                WindowImplRiscos *window = FindWindow(block[0]);
                if(window != NULL && modalDepth == 0) used = window->OnKey(code);
            }
            if(!used) {
                // Let the rest of the desktop have it (F12, hot keys...).
                _kernel_swi_regs r = {};
                r.r[0] = code;
                Swi(Wimp_ProcessKey, &r);
            }
            break;
        }

        case EV_MENU:
            HandleMenuSelection(block);
            break;

        case EV_MESSAGE:
        case EV_MESSAGE_RECORDED:
            HandleMessage(reason, block);
            break;

        case EV_MESSAGE_ACK:
            SlicerNotRunning(block);
            break;
    }
}

static void StepEventLoop() {
    static int block[64];

    RunTimers();
    // Copy the list: drawing can create or destroy windows.
    std::vector<WindowImplRiscos *> current = windows;
    for(WindowImplRiscos *window : current) {
        if(std::find(windows.begin(), windows.end(), window) == windows.end()) continue;
        // A quick frame was drawn while the view moved: once it stops, draw
        // the whole frame.
        if(window->draftShown && !window->ViewMoving()) window->Invalidate();
        if(window->needsRender) window->Render();
    }
    if(quitRequested) return;

    // When to wake up with nothing else happening: at once if there is
    // drawing to do, for the next timer, and every 2 cs while the pointer is
    // over a window or a button is held, to follow it.
    unsigned now = NowCs();
    bool wantNull = false;
    unsigned wake = now + 100;
    for(WindowImplRiscos *window : windows) {
        if(window->needsRender && window->visible) {
            wantNull = true;
            wake = now;
        }
    }
    for(TimerImplRiscos *timer : timers) {
        if(!timer->armed) continue;
        if(!wantNull || (int)(timer->deadline - wake) < 0) wake = timer->deadline;
        wantNull = true;
    }
    if(mouse.under != NULL || mouse.heldWindow != NULL) {
        if(!wantNull || (int)(now + 2 - wake) < 0) wake = now + 2;
        wantNull = true;
    }
    for(WindowImplRiscos *window : windows) {
        if(!window->draftShown) continue;
        if(!wantNull || (int)(now + 2 - wake) < 0) wake = now + 2;
        wantNull = true;
    }
    if(fresh.active) {
        // Look at the field often: what is typed into it comes with no event.
        if(!wantNull || (int)(now + 2 - wake) < 0) wake = now + 2;
        wantNull = true;
    }
    if(settingsImpl && settingsImpl->dirty) {
        if(!wantNull) wake = now + 200;
        wantNull = true;
    }
    if((int)(wake - now) < 0) wake = now;

    _kernel_swi_regs r = {};
    r.r[0] = wantNull ? 0 : 1;       // bit 0 masks null events
    r.r[1] = Addr(block);
    r.r[2] = (int)wake;
    if(Swi(Wimp_PollIdle, &r) != NULL) return;
    int reason = r.r[0];

    if(reason == EV_NULL && settingsImpl && settingsImpl->dirty &&
       mouse.heldWindow == NULL) {
        settingsImpl->Save();
    }
    HandleEvent(reason, block);
}

//-----------------------------------------------------------------------------
// Application-wide APIs
//-----------------------------------------------------------------------------

std::vector<Platform::Path> GetFontFiles() {
    // TrueType fonts for text in sketches: those shipped in the application,
    // and any directory named by SolveSpace$Fonts.
    std::vector<Platform::Path> fonts;
    std::vector<std::string> directories = { "/<SolveSpace$Dir>/res/fonts" };
    std::string extra = ReadVariable("SolveSpace$Fonts");
    if(!extra.empty()) directories.push_back(UnixPathFromRiscos(extra));

    for(const std::string &directory : directories) {
        DIR *dir = opendir(directory.c_str());
        if(dir == NULL) continue;
        while(struct dirent *entry = readdir(dir)) {
            Platform::Path path = Platform::Path::From(directory).Join(entry->d_name);
            if(path.HasExtension("ttf") || path.HasExtension("otf")) fonts.push_back(path);
        }
        closedir(dir);
    }
    return fonts;
}

//-----------------------------------------------------------------------------
// File > Slice: hand the exported STL to CuraSlice
//-----------------------------------------------------------------------------

static std::string slicePath;       // the file on offer, as a RISC OS name
static int sliceRef = 0;            // my_ref of the DataOpen that offers it

void SlicerPrepare() {
    _kernel_swi_regs r = {};
    r.r[0] = 8;                     // create directory; no error if it is there
    r.r[1] = Addr("<Wimp$ScrapDir>.SolveSpace");
    Swi(OS_File, &r);
}

void SlicerSend(const std::string &stem) {
    std::string name = "<Wimp$ScrapDir>.SolveSpace." + stem + "/stl";
    char full[256];
    _kernel_swi_regs r = {};
    r.r[0] = 17;                    // is the file there? (The export says why if not.)
    r.r[1] = Addr(name.c_str());
    if(Swi(OS_File, &r) != NULL || r.r[0] != 1) return;
    int filetype = ((unsigned)r.r[2] >> 20) == 0xFFF ? (r.r[2] >> 8) & 0xFFF : 0xFFD;
    r.r[0] = 37;                    // the full name, with the variable read
    r.r[1] = Addr(name.c_str());
    r.r[2] = Addr(full);
    r.r[3] = 0;
    r.r[4] = 0;
    r.r[5] = sizeof(full);
    if(Swi(OS_FSControl, &r) != NULL || r.r[5] < 1 || strlen(full) > 200) return;
    slicePath = full;

    // Message_DataOpen, to everyone: CuraSlice claims files ending /stl. If
    // nobody does, the message comes back and CuraSlice is started.
    int message[64] = {};
    snprintf((char *)&message[11], 208, "%s", full);
    message[0] = (44 + (int)strlen(full) + 4) & ~3;
    message[4] = MSG_DATAOPEN;
    message[10] = filetype;
    r.r[0] = EV_MESSAGE_RECORDED;
    r.r[1] = Addr(message);
    r.r[2] = 0;
    if(Swi(Wimp_SendMessage, &r) == NULL) sliceRef = message[2];
}

// The offer came back: CuraSlice isn't running.
static void SlicerNotRunning(int *message) {
    if(message[4] != MSG_DATAOPEN || message[2] != sliceRef || slicePath.empty()) return;
    sliceRef = 0;
    const char *dir = getenv("CuraSlice$Dir");
    if(dir == NULL || *dir == 0) {
        Error("%s", "CuraSlice wasn't found. Open the directory that holds !CuraSlice, "
                    "so that the Filer has seen it, and choose Slice again.");
        return;
    }
    std::string command = "Run <CuraSlice$Dir>.!Run " + slicePath;
    _kernel_swi_regs r = {};
    r.r[0] = Addr(command.c_str());
    Swi(Wimp_StartTask, &r);
}

//-----------------------------------------------------------------------------
// STEP files: running StepConv (importstep.cpp reads what it writes)
//-----------------------------------------------------------------------------

std::string StepCacheDirectory() {
#if defined(RISCOS_HOST_TEST)
    const char *dir = getenv("SOLVESPACE_STEPCACHE");
    return dir != NULL ? dir : "/tmp";
#else
    _kernel_swi_regs r = {};
    r.r[0] = 8;                     // create directory; no error if it is there
    r.r[1] = Addr("<Wimp$ScrapDir>.SolveSpace");
    Swi(OS_File, &r);
    r.r[0] = 8;
    r.r[1] = Addr("<Wimp$ScrapDir>.SolveSpace.Step");
    Swi(OS_File, &r);
    return "/<Wimp$ScrapDir>/SolveSpace/Step";
#endif
}

// Runs the converter and waits for it. It is a program of its own (most of
// it OpenCASCADE), started as a task: until it finishes the desktop waits,
// with the hourglass on. It leaves "100 done" or "-1 <what went wrong>" in
// a status file.
// Runs StepConv with these arguments (file names as Unix paths) and the
// status file; returns its last status line ("100 done ...") in *status.
bool RunStepConverterWith(const std::vector<std::string> &args, std::string *status,
                          std::string *error) {
    std::string statusPath = StepCacheDirectory() + "/Status";
    remove(statusPath.c_str());

#if defined(RISCOS_HOST_TEST)
    const char *program = getenv("SOLVESPACE_STEPCONV");
    if(program == NULL) { *error = "SOLVESPACE_STEPCONV isn't set"; return false; }
    std::string command = std::string(program) + " -p '" + statusPath + "'";
    for(const std::string &a : args) command += " '" + a + "'";
    if(system(command.c_str()) == -1) { *error = "the converter couldn't be run"; return false; }
#else
    {
        _kernel_swi_regs r = {};
        r.r[0] = 17;
        r.r[1] = Addr("<SolveSpace$Dir>.StepConv");
        if(Swi(OS_File, &r) != NULL || r.r[0] != 1) {
            *error = "StepConv, the converter, isn't in !SolveSpace";
            return false;
        }
    }
    std::string command = "Run <SolveSpace$Dir>.StepRun -p " + RiscosPathFromUnix(statusPath);
    for(const std::string &a : args) {
        command += " " + (a.size() > 0 && a[0] == '-' ? a : RiscosPathFromUnix(a));
    }
    if(command.size() > 1000) { *error = "its file name is too long"; return false; }
    _kernel_swi_regs r = {};
    Swi(Hourglass_On, &r);
    r.r[0] = Addr(command.c_str());
    _kernel_oserror *failed = Swi(Wimp_StartTask, &r);
    _kernel_swi_regs h = {};
    Swi(Hourglass_Off, &h);
    if(failed != NULL) { *error = failed->errmess; return false; }
#endif

    if(!ReadFile(Platform::Path::From(statusPath), status) || status->empty()) {
        *error = "the converter stopped without saying why (it may have run out of memory)";
        return false;
    }
    while(!status->empty() && (status->back() == '\n' || status->back() == '\r')) {
        status->pop_back();
    }
    int percent = atoi(status->c_str());
    if(percent == 100) return true;
    size_t space = status->find(' ');
    *error = percent < 0 && space != std::string::npos ? status->substr(space + 1)
                                                        : "the converter didn't finish";
    return false;
}

bool RunStepConverter(const std::string &in, const std::string &out, std::string *error) {
    remove(out.c_str());
    std::string status;
    return RunStepConverterWith({ in, out }, &status, error);
}

void OpenInBrowser(const std::string &url) {
    // The URI module passes it to whichever browser is set up.
    _kernel_swi_regs r = {};
    r.r[0] = 0;
    r.r[1] = Addr(url.c_str());
    r.r[2] = taskHandle;
    if(Swi(URI_Dispatch, &r) != NULL) {
        std::string command = "URIdispatch " + url;
        r.r[0] = Addr(command.c_str());
        Swi(Wimp_StartTask, &r);
    }
}

std::vector<std::string> InitGui(int argc, char **argv) {
    // Printing from a Wimp task opens a command window: send it to a file.
    if(!ReadVariable("Wimp$ScrapDir").empty()) {
        if(freopen("/<Wimp$ScrapDir>/SolveSpaceLog", "w", stderr) != NULL) {
            setvbuf(stderr, NULL, _IOLBF, 0);
        }
    }

    static const int messages[] = {
        MSG_DATASAVEACK, MSG_DATALOAD, MSG_DATALOADACK, MSG_PREQUIT,
        MSG_DATAOPEN,       // so that File > Slice's unclaimed offer comes back
        MSG_MODECHANGE, MSG_MENUSDELETED, 0
    };
    _kernel_swi_regs r = {};
    r.r[0] = 380;
    r.r[1] = TASK_WORD;
    r.r[2] = Addr("SolveSpace");
    r.r[3] = Addr(messages);
    _kernel_oserror *error = Swi(Wimp_Initialise, &r);
    if(error != NULL) {
        // Usually "Window Manager is currently in use": run from a TaskWindow.
        printf("%s\n(Start SolveSpace by double-clicking its application.)\n", error->errmess);
        exit(1);
    }
    taskHandle = r.r[1];
    atexit(CloseDownWimp);

#if defined(_OPENMP)
    // MWC: the Boolean and mesh work runs in parallel through OpenMP, on the
    // worker cores when MWC is loaded (riscos-crossdev's libgomp asks MWC how
    // many there are). Without MWC there is one core and the work stays on
    // this thread, as before. SolveSpace$MWC set to 0 keeps it there anyway.
    {
        std::string mwc = ReadVariable("SolveSpace$MWC");
        if(!mwc.empty() && mwc[0] == '0') omp_set_num_threads(1);
        // How long (ms) a loop has to be expected to take on one core
        // before it's run in parallel (see SParallelGate).
        std::string min = ReadVariable("SolveSpace$MWCMin");
        if(!min.empty() && atof(min.c_str()) >= 0) SParallelGate::minSecs = atof(min.c_str()) / 1000;
        fprintf(stderr, "SolveSpace: %d thread%s for geometry\n", omp_get_max_threads(),
                omp_get_max_threads() == 1 ? "" : "s");
    }
#endif

    ReadMode();
    InitEgl();

    {
        _kernel_swi_regs r = {};
        r.r[0] = 18;                 // look a module up by name
        r.r[1] = Addr("RISC3D");
        gpuPresent = Swi(OS_Module, &r) == NULL;
    }

    // The icon bar icon: !solvespace, from the application's !Sprites.
    int icon[9] = {};
    icon[0] = -1;                    // on the right of the bar
    icon[1] = 0;  icon[2] = 0;
    icon[3] = 68; icon[4] = 68;
    icon[5] = 0x0000301A;            // a sprite, centred; tell us about clicks
    strcpy((char *)&icon[6], "!solvespace");
    r.r[1] = Addr(icon);
    if(Swi(Wimp_CreateIcon, &r) == NULL) iconBarIcon = r.r[0];

    // English unless the user has chosen a language from the Help menu
    // (SolveSpace remembers that in its settings and applies it itself).
    SetLocale("en_US");

    // A file named on the command line comes in RISC OS form.
    std::vector<std::string> args;
    for(int i = 0; i < argc; i++) {
        args.push_back(i == 0 ? std::string(argv[i]) : UnixPathFromRiscos(argv[i]));
    }
    return args;
}

void RunGui() {
    // A check of the STEP linker, without the desktop (importstep.cpp).
    if(const char *converted = getenv("SOLVESPACE_STEPCHECK")) {
        if(*converted != 0) exit(StepSelfCheck(converted));
    }
    // A check of the FreeCAD importer, without the desktop: "file|what".
    // The file is named as on RISC OS, and passed on as a dragged file
    // would be, as a Unix name.
#if defined(RISCOS_HOST_TEST)
    if(getenv("SOLVESPACE_COMPATTEST")) SS.compatibilityMode = true;
#endif
    if(const char *fcstd = getenv("SOLVESPACE_FCSTDCHECK")) {
        if(*fcstd != 0) {
            // Names given as on RISC OS are passed on as Unix ones, as the
            // desktop would. The report can go to a file of its own
            // (SOLVESPACE_FCSTDOUT): output redirected by the command line
            // ends when StepConv, a task of its own, has run.
            for(const char *var : { "SOLVESPACE_FCSTDSAVE", "SOLVESPACE_FCSTDSTL", "SOLVESPACE_FCSTDSTEP" }) {
                const char *v = getenv(var);
                if(v && *v) setenv(var, UnixPathFromRiscos(v).c_str(), 1);
            }
            if(const char *out = getenv("SOLVESPACE_FCSTDOUT")) {
                if(*out) freopen(UnixPathFromRiscos(out).c_str(), "w", stdout);
            }
            std::string spec = fcstd;
            size_t bar = spec.find('|');
            std::string file = spec.substr(0, bar);
            spec = UnixPathFromRiscos(file) + (bar == std::string::npos ? "" : spec.substr(bar));
#if defined(_OPENMP)
            printf("SolveSpace: %d thread%s for geometry\n", omp_get_max_threads(),
                   omp_get_max_threads() == 1 ? "" : "s");
#endif
            int fcResult = FcstdSelfCheck(spec.c_str());
            fflush(stdout);
            fflush(stderr);
            _exit(fcResult);
        }
    }
#if defined(RISCOS_HOST_TEST)
    // The Linux test can't drag a file in: this links one as a drop would.
    // Several files, separated by ";", are linked one after another.
    if(const char *link = getenv("SOLVESPACE_STEPLINK")) {
        std::string list = link;
        size_t start = 0;
        while(start < list.size()) {
            size_t end = list.find(';', start);
            if(end == std::string::npos) end = list.size();
            std::string one = list.substr(start, end - start);
            if(!one.empty()) Group::MenuGroup(Command::GROUP_LINK, Platform::Path::From(one));
            start = end + 1;
        }
    }
#if defined(RISCOS_HOST_TEST)
    // And save what was linked (to test compatibility mode).
    if(const char *save = getenv("SOLVESPACE_SAVEAS")) {
        SS.SaveToFile(Platform::Path::From(save));
    }
#endif
    // And it can't click the text window's links: this shows the
    // configuration page.
    if(getenv("SOLVESPACE_SHOWCONFIG")) {
        SS.TW.GoToScreen(TextWindow::Screen::CONFIGURATION);
        SS.ScheduleShowTW();
    }
#endif
    quitRequested = false;
    while(!quitRequested) StepEventLoop();
}

void ExitGui() {
    quitRequested = true;
}

void ClearGui() {
    if(settingsImpl) settingsImpl->Save();
    if(wimpMenu.open) CloseWimpMenu();
    wimpMenu.root = NULL;
    iconBarMenu = NULL;
    if(eglDisplay != EGL_NO_DISPLAY) {
        eglMakeCurrent(eglDisplay, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    CloseDownWimp();
}

}
} // namespace SolveSpace
