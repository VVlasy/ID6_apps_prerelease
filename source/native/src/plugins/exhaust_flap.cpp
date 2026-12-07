// Standalone Exhaust Flap menu: My Vehicle -> Exhaust Flap, laid out like iDrive 6's own mode pages: the state title in
// its colour (orange Open, blue Closed, grey Auto), two description lines and the buttons (Open or Close, Auto) on the
// left, the car seen from behind on the right. A picture rendered from the unit's own 3D car has an arrival (12 frames
// of a camera swinging in, with fade) played when the page comes up; then the accent fades in over the tailpipes: the bores glow warm and breathe while the flap is
// held open, take a cool blue rim while it is held closed, and stay plain metal in Auto. A change fades the old accent out
// first. Pace and switches from animation.txt next to the plugin. The buttons drive the same worker as MHD+ Suite's flap
// page; the hold's state file is read on focus and every 2 s while shown. In Auto the Auto button is greyed out. With
// the ignition off (the DME does not answer a read) both buttons are greyed out and the bottom line says "Turn on ignition".
// OPTION menu: "Picture", "Arrival" and "Remember" open radio lists (BMW's radiobutton); the choices are kept in
// settings.txt next to the plugin. Remember applies the last confirmed choice again after the head unit starts.
// Picture n's image, accents and arrivals sit 100 * n image ids above picture 0's; its arrival in style s
// (0 drive in, 1 reverse in, 2 swing in, 3 fade in) at +40 + 12 s. A picture without the chosen style fades in.
// Framework use is limited to calls the other iDriveDeck plugins already make; setProperty and Parcel(bool), which only
// the entrynav BoostDeck uses, are looked up at run time, so a framework without them still loads the plugin.
// -DEXHAUST_FLAP_ARRIVAL=0 builds the page without arrivals (the former Exhaust Flap Classic; no longer shipped).
// Everything but pluginAppInfo has internal linkage, so it cannot bind to another plugin's code in the HMI process.
#ifndef EXHAUST_FLAP_APP
#define EXHAUST_FLAP_APP "ExhaustFlap"
#endif
#ifndef EXHAUST_FLAP_ARRIVAL
#define EXHAUST_FLAP_ARRIVAL 1
#endif
#define EXHAUST_FLAP_DIR "/var/opt/hmi/data/ID5/Plugins/" EXHAUST_FLAP_APP
#include "plugin_factory.h"
#include "diagnostic_worker.h"
#include "diagnostic_gateway.h"
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

namespace {
const unsigned kPoll = 0x45584850u;    // 'EXHP', private to this app
const unsigned kClear = 0x45584843u;   // 'EXHC'
const unsigned kBeat = 0x45584842u;    // 'EXHB'
const unsigned kAnim = 0x45584841u;    // 'EXHA'
const unsigned kRest = 0x45584852u;    // 'EXHR'
const unsigned kRestore = 0x4558484du; // 'EXHM': the remembered state is applied after a start
const unsigned kPreload = 0x45584846u; // 'EXHF': the arrival's frames are read into memory
const char kWorker[] = EXHAUST_FLAP_DIR "/exhaust-flap-worker-qnx";
const char kGatewayFile[] = EXHAUST_FLAP_DIR "/gateway-ip.txt";
// "frame_ms=40 pulse=1 pulse_ms=110 arrive_ms=80 auto_off=1 arrival=0 pictures=4 drive=10 reverse=10 swing=10 fade=15",
// written by the generator: drive/reverse/swing/fade bit n = picture n has those frames; arrival = the default style;
// auto_off: 0 leave the Auto button, 1 grey it out in Auto, 2 hide it in Auto
const char kAnimFile[] = EXHAUST_FLAP_DIR "/animation.txt";
const char kHoldFile[] = "/dev/shmem/idd-exhaust-hold";   // written by the worker's hold
enum { kAuto = 0, kOpen = 1, kClosed = 2, kUnknown = 3 };
const unsigned kPage = 100u;
const unsigned kToggleButton = 215u, kAutoButton = 216u;
// Ignition: the page asks the DME a read (the worker's --read, 22 60FD, nothing is sent to the flap) when it is shown and
// then every few seconds while it stays shown. No DME reply means the ignition is off: both buttons are greyed out and
// the bottom line says so. The OPTION menu (picture, arrival, left fade) stays usable; it does not touch the car.
enum { kIgnUnknown = 0, kIgnOn = 1, kIgnOff = 2 };
const unsigned kProbe = 9u;                                  // requested_ while the worker runs a probe, not a flap mode
const unsigned kProbeOnMs = 10000u, kProbeOffMs = 4000u;     // probe again after this long, ignition on / off
const char kTurnOn[] = "Turn on ignition";
const unsigned kRestMs = 1500u;        // away this long, the page counts as left: the next focus plays the arrival again
const unsigned kBeatMs = 2000u;
// image ids (ExhaustFlap_ALL_Images.zip): one id space for all plugin apps; 58200..58699 is this app's (see the generator)
const unsigned kTitle[4] = {58212u, 58210u, 58211u, 58213u};   // auto, open, closed, unknown
const unsigned kNone = 58310u;                                  // the accent strip, empty
// The glow: open fades in over the images from 58311, closed from 58321, the open glow breathes over those from 58331.
// How many of each the archive holds comes from animation.txt (glow_steps, breath_steps; at most kFade and kPulse):
// the head unit shows no images at all when the archive is larger than 1 MiB (measured), so their number is a budget.
const unsigned kFadeFirst[3] = {0u, 58311u, 58321u}, kFade = 10u;   // open, closed: faint ... full
const unsigned kPulseFirst = 58331u, kPulse = 8u;               // open, breathing: full ... faint
const unsigned kCar = 58300u;                                   // the car, still
const unsigned kMaxCars = 4u, kCarAction = 31u, kCarStride = 100u;   // Picture list actions 31..34 (MAX_CARS, CAR_ACTION)
const unsigned kStyleAction = 35u, kStyles = 5u, kFadeStyle = 3u, kOff = 4u;   // Arrival list 35..39: drive, reverse,
                                                                                  // swing, fade, off
const unsigned kPictureRadio = 80u, kStyleRadio = 85u;          // the lists' raBoolModels
// Remember list 1300, 1301: off, on (REMEMBER_ACTION; no action may share an id with a model: v0723..v0725). On: the
// last confirmed choice (open, closed, auto) is kept in settings.txt and applied again after the head unit starts, once
// the DME answers, and the hold keeps asking for kLingerMs after the DME went silent (a short stop).
const unsigned kRememberAction = 1300u, kRememberRadio = 90u;
const unsigned kRestoreMs = 10000u, kRestoreForMs = 600000u;    // after a start: ask the DME this often, for this long
const char kLinger[] = "600000";                                // the worker's --linger, ms
const char kSettingsFile[] = EXHAUST_FLAP_DIR "/settings.txt";  // "car=<n> arrival=<style> remember=<0|1> last=<mode>"
const unsigned kArriveFirst = 40u, kArrive = 12u;               // a picture's arrivals, above its own id
const unsigned kMaxFrames = 48u;                                // most frames an arrival from files may have
// runtime=1 in animation.txt: the arrival's frames are files in arrival/ (p<picture>-s<style>-<frame>.png), shown through
// a raImageModel in a component over the still car, which is hidden again when the arrival ends (FRAME_MODEL, _COMPONENT).
const unsigned kFrameModel = 70u, kFrameComponent = 234u;
const char kFrameDir[] = EXHAUST_FLAP_DIR "/arrival/";
const unsigned kAccentModel = 72u;   // picture n's accent: model 72 + n, its own small image component (ACCENT_MODEL)

// A component property at run time (1 enabled, 2 selectable, 3 visible), resolved on first use. Returns false and does
// nothing where the framework lacks either symbol.
bool setBoolProperty(bmw::PluginApp* app, unsigned component, unsigned property, bool value) {
    typedef void (*Construct)(bmw::Parcel*, bool);
    typedef void (*Set)(bmw::PluginApp*, unsigned, unsigned, const bmw::Parcel&);
    static Construct construct = 0;
    static Set set = 0;
    static int found = 0;   // 0 not looked up, 1 found, -1 missing
    if (!found) {
        const char ctorName[] = "_ZN3bmw6ParcelC1Eb", setName[] = "_ZN3bmw9PluginApp11setPropertyEjjRKNS_6ParcelE";
        void* c = dlsym(RTLD_DEFAULT, ctorName);
        void* s = dlsym(RTLD_DEFAULT, setName);
        if (!c || !s) {   // a framework the HMI loaded privately: the plugin's own reference to it, already in memory
            void* framework = dlopen("libAppFramework.A.so", RTLD_LAZY);
            if (framework) { c = dlsym(framework, ctorName); s = dlsym(framework, setName); }
        }
        found = c && s ? 1 : -1;
        if (found > 0) { memcpy(&construct, &c, sizeof c); memcpy(&set, &s, sizeof s); }
        FILE* note = fopen("/dev/shmem/idd-" EXHAUST_FLAP_APP "-ui", "w");   // for the tool's Status
        if (note) { fprintf(note, "setProperty=%s\n", found > 0 ? "found" : "missing"); fclose(note); }
    }
    if (found < 0) return false;
    union { unsigned raw[5]; double align; } storage;   // sizeof(bmw::Parcel) == 20
    bmw::Parcel* parcel = reinterpret_cast<bmw::Parcel*>(&storage);
    construct(parcel, value);
    set(app, component, property, *parcel);
    parcel->~Parcel();
    return true;
}
// Pictures from files, shown at run time: bmw::Image(path) reads the whole file (libCoreFramework, Image::load) and
// PluginApp::updateModel(model, const Image&) hands it to the HMI for a raImageModel. No image archive is involved, so
// its 1 MiB limit is not either. bmw::Image is 32 bytes: the path (BasicString, +0), a BufferStream (+4, 24 bytes), a
// "loaded" flag (+0x1c); it has no exported destructor, so its two members are destroyed here as the framework's own
// constructor does when it unwinds. The three symbols are looked up at run time: a framework without them still loads
// the plugin, and the arrival is then skipped.
struct FrameImage { unsigned raw[8]; };
typedef void (*ImageConstruct)(void*, bmw::BasicString<char>*);   // Image(BasicString<char>): the string by reference
typedef void (*ImageDestroy)(void*);
typedef void (*ImageUpdate)(bmw::PluginApp*, unsigned, const void*);
ImageConstruct gImageConstruct = 0;
ImageDestroy gStreamDestroy = 0;
ImageUpdate gImageUpdate = 0;
bool imageApi() {
    static int found = 0;   // 0 not looked up, 1 found, -1 missing
    if (!found) {
        const char ctorName[] = "_ZN3bmw5ImageC1ENS_11BasicStringIcEE", dtorName[] = "_ZN3bmw12BufferStreamD1Ev",
                   updateName[] = "_ZN3bmw9PluginApp11updateModelEjRKNS_5ImageE";
        void* c = dlsym(RTLD_DEFAULT, ctorName);
        void* d = dlsym(RTLD_DEFAULT, dtorName);
        void* u = dlsym(RTLD_DEFAULT, updateName);
        if (!c || !d) {
            void* core = dlopen("libCoreFramework.A.so", RTLD_LAZY);
            if (core) { c = dlsym(core, ctorName); d = dlsym(core, dtorName); }
        }
        if (!u) {
            void* framework = dlopen("libAppFramework.A.so", RTLD_LAZY);
            if (framework) u = dlsym(framework, updateName);
        }
        found = c && d && u ? 1 : -1;
        if (found > 0) {
            memcpy(&gImageConstruct, &c, sizeof c); memcpy(&gStreamDestroy, &d, sizeof d); memcpy(&gImageUpdate, &u, sizeof u);
        }
        FILE* note = fopen("/dev/shmem/idd-" EXHAUST_FLAP_APP "-ui", "a");   // for the tool's Status
        if (note) { fprintf(note, "imageFromFile=%s\n", found > 0 ? "found" : "missing"); fclose(note); }
    }
    return found > 0;
}
void freeImage(FrameImage* image) {
    void* at = image;
    gStreamDestroy(image->raw + 1);                                  // the BufferStream at +4
    static_cast<bmw::BasicString<char>*>(at)->~BasicString();        // the path at +0
}
bool loadImage(FrameImage* image, const char* path) {   // false: no such file, or the framework cannot
    if (!imageApi() || access(path, R_OK) != 0) return false;
    memset(image, 0, sizeof *image);
    bmw::BasicString<char> name(path);
    gImageConstruct(image, &name);
    if (!(image->raw[7] & 0xffu)) { freeImage(image); return false; }   // the "loaded" flag at +0x1c
    return true;
}
unsigned nowMs() {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<unsigned>(t.tv_sec) * 1000u + static_cast<unsigned>(t.tv_nsec / 1000000);
}
struct Run { unsigned first; unsigned count; int step; };

class ExhaustFlap : public bmw::PluginApp {
    pid_t child_;
    int pipe_;
    unsigned generation_;
    char result_[128];
    size_t used_;
    unsigned requested_;   // mode of the request in flight
    unsigned current_;     // what the hold file says; kAuto when there is none
    bool focused_;
    unsigned beat_;        // heartbeat chain id
    unsigned anim_;        // animation chain id: a tick from an older sequence does nothing
    Run runs_[2];          // what is left to play: at most a fade out, then a fade in
    unsigned nRuns_, run_, frame_;
    bool pulsing_;
    int pulseDir_;
    unsigned pulseAt_;
    unsigned frameMs_, pulseMs_, arriveMs_, autoOff_, pictures_, defaultStyle_, fade_, pulse_;
    unsigned styleMask_[4];  // per arrival style: bit n = picture n has its frames
    bool pulseOn_;
    unsigned car_;         // the picked picture, 0 = the default
    unsigned style_;       // the picked arrival style
    unsigned remember_;    // Remember on
    unsigned last_;        // the last confirmed choice (kAuto, kOpen, kClosed)
    unsigned restore_;     // the choice to apply once the DME answers; kAuto = none
    unsigned restoreLeft_; // ms the restore keeps asking
    bool arriving_;        // the car is still arriving; the accent waits for it
    unsigned arriveStart_; // nowMs() when the arrival began: the frame shown follows the clock, late ones are skipped
    unsigned arriveShown_; // the frame on screen, kMaxFrames = none yet
    unsigned arriveFrames_;   // frames of an arrival (arrive_frames in animation.txt)
    FrameImage frames_[kMaxFrames];   // the arrival's frames in memory (frames from files)
    unsigned nFrames_, framesCar_, framesStyle_;
    unsigned drawn_, drawMs_, drawMaxMs_, loadMs_;   // the last arrival, for the tool's Status
    bool resting_;         // the page was left: the car stands at the arrival's first frame
    unsigned ignition_;    // kIgnUnknown until the first probe answers
    unsigned sinceProbe_;  // ms since the last probe started, counted in heartbeats
    unsigned pending_;     // a press made while a probe ran: mode + 1, started when the probe ends
    bool turnOnShown_;     // the bottom line shows kTurnOn
    unsigned clearTag_;    // the pending clear of a result line; a newer press or result replaces it (probes do not)
    bool runtime_;         // the arrival's frames are files, not images of the archive
    bool framesShown_;     // the frame component is visible, over the still car

    static unsigned keyValue(const char* line, const char* key, unsigned fallback, unsigned lo, unsigned hi) {
        const char* at = strstr(line, key);
        unsigned v;
        if (!at || sscanf(at + strlen(key), "%u", &v) != 1 || v < lo || v > hi) return fallback;
        return v;
    }
    void readAnimation() {
        FILE* f = fopen(kAnimFile, "r");
        char line[256] = "";
        if (f) { if (!fgets(line, sizeof line, f)) line[0] = 0; fclose(f); }
        frameMs_ = keyValue(line, "frame_ms=", 40u, 16u, 500u);
        pulseMs_ = keyValue(line, "pulse_ms=", 110u, 30u, 1000u);
        fade_ = keyValue(line, "glow_steps=", kFade, 1u, kFade);
        pulse_ = keyValue(line, "breath_steps=", kPulse, 2u, kPulse);
        pulseOn_ = keyValue(line, "pulse=", 1u, 0u, 1u) == 1u;
        arriveMs_ = keyValue(line, "arrive_ms=", 80u, 16u, 500u);
        arriveFrames_ = keyValue(line, "arrive_frames=", kArrive, 2u, kMaxFrames);
        pictures_ = keyValue(line, "pictures=", 1u, 1u, kMaxCars);
        defaultStyle_ = keyValue(line, "arrival=", 0u, 0u, kOff);
        const char* keys[4] = {"drive=", "reverse=", "swing=", "fade="};
        for (unsigned s = 0; s < 4u; ++s)
            styleMask_[s] = EXHAUST_FLAP_ARRIVAL ? keyValue(line, keys[s], 0u, 0u, (1u << kMaxCars) - 1u) : 0u;
        autoOff_ = keyValue(line, "auto_off=", 1u, 0u, 2u);
        runtime_ = EXHAUST_FLAP_ARRIVAL && keyValue(line, "runtime=", 0u, 0u, 1u) == 1u;
    }

    static unsigned holdMode() {
        FILE* f = fopen(kHoldFile, "r");
        char line[200];
        unsigned mode = kUnknown, v;
        if (!f) return kAuto;
        if (fgets(line, sizeof line, f) && sscanf(line, "mode=%u", &v) == 1 && v <= 2u) mode = v;
        fclose(f);
        return mode;
    }
    void status(const char* value) { updateModel(51u, bmw::BasicString<char>(value)); turnOnShown_ = false; }
    void setIgnition(unsigned value) {
        if (value == ignition_) return;
        ignition_ = value;
        buttons();
        if (value == kIgnOff) { status(kTurnOn); turnOnShown_ = true; }
        else if (turnOnShown_) status("");
    }
    void describe() {
        const char* line1 = current_ == kOpen ? "Flap held open." :
                            current_ == kClosed ? "Flap held closed." :
                            current_ == kAuto ? "The DME decides." : "Reading the flap...";
        const char* line2 = current_ == kOpen ? "Full sound at any load." :
                            current_ == kClosed ? "Released above 4000 rpm." :
                            current_ == kAuto ? "Follows load and mode." : "";
        updateModel(66u, bmw::ImageID(kTitle[current_ & 3u]));
        updateModel(53u, bmw::BasicString<char>(line1));
        updateModel(54u, bmw::BasicString<char>(line2));
        // Two leading spaces: the HMI draws a button's text flush with its focus box, so the box starts 20 units left of
        // the text column (the generator's BUTTON_INSET) and the text keeps clear of its edge.
        updateModel(52u, bmw::BasicString<char>(current_ == kOpen ? "  Close" : "  Open"));
        buttons();
    }
    // Ignition off: both buttons greyed out and not selectable. Otherwise the toggle is usable and Auto follows auto_off.
    void buttons() {
        const bool off = ignition_ == kIgnOff;
        setBoolProperty(this, kToggleButton, 1u, !off);
        setBoolProperty(this, kToggleButton, 2u, !off);
        if (off) {
            setBoolProperty(this, kAutoButton, 1u, false);
            setBoolProperty(this, kAutoButton, 2u, false);
            setBoolProperty(this, kAutoButton, 3u, true);
        } else autoButton();
    }
    // In Auto the Auto button has nothing to do: greyed out (auto_off=1) or hidden (auto_off=2). Set on every state
    // change and before the page is first shown, as BoostDeck sets its gauges' visibility in onInit.
    void autoButton() {
        if (!autoOff_) {   // leave it usable (it may have been greyed out while the ignition was off)
            setBoolProperty(this, kAutoButton, 1u, true);
            setBoolProperty(this, kAutoButton, 2u, true);
            setBoolProperty(this, kAutoButton, 3u, true);
            return;
        }
        const bool inAuto = current_ == kAuto;
        if (autoOff_ == 1u) {
            setBoolProperty(this, kAutoButton, 1u, !inAuto);
            setBoolProperty(this, kAutoButton, 2u, !inAuto);
            setBoolProperty(this, kAutoButton, 3u, true);
        } else {
            setBoolProperty(this, kAutoButton, 1u, true);
            setBoolProperty(this, kAutoButton, 2u, true);
            setBoolProperty(this, kAutoButton, 3u, !inAuto);
        }
    }
    void postEvent(unsigned key, unsigned tag, unsigned delay) {
        bmw::Parcel data;
        data.writeUInt32(key);
        data.writeUInt32(tag);
        post(bmw::Message(0x40000003u, data), delay);
    }
    void postPoll() { postEvent(kPoll, generation_, 100u); }
    void accent(unsigned id) { updateModel(kAccentModel + car_, bmw::ImageID(id + car_ * kCarStride)); }
    void otherAccentsOff() {   // only the shown picture's accent component carries a glow
        for (unsigned i = 0; i < pictures_; ++i)
            if (i != car_) updateModel(kAccentModel + i, bmw::ImageID(kNone + i * kCarStride));
    }
    bool hasStyle(unsigned s) const { return s == kOff || (s < kOff && styleMask_[s] != 0u); }
    void stillCar() { updateModel(67u, bmw::ImageID(kCar + car_ * kCarStride)); }
    unsigned arrivalStyle() const {   // the chosen style if this picture has it, else its fade, else none (kOff)
        if (style_ >= kOff) return kOff;
        if ((styleMask_[style_] >> car_) & 1u) return style_;
        return ((styleMask_[kFadeStyle] >> car_) & 1u) ? kFadeStyle : kOff;
    }
    bool arrives() const { return arrivalStyle() != kOff; }
    void freeFrames() {
        for (unsigned i = 0; i < nFrames_; ++i) freeImage(&frames_[i]);
        nFrames_ = 0;
    }
    // The chosen arrival's frames, read into memory once (per picture and style): nothing is read from the disk while
    // the arrival plays.
    void loadFrames() {
        const unsigned style = arrivalStyle();
        if (!runtime_ || style == kOff) { freeFrames(); return; }
        if (nFrames_ && framesCar_ == car_ && framesStyle_ == style) return;
        freeFrames();
        const unsigned from = nowMs();
        for (unsigned i = 0; i < arriveFrames_; ++i) {
            char path[sizeof kFrameDir + 32];
            snprintf(path, sizeof path, "%sp%u-s%u-%02u.png", kFrameDir, car_, style, i);
            if (!loadImage(&frames_[i], path)) break;
            nFrames_ = i + 1u;
        }
        framesCar_ = car_; framesStyle_ = style;
        loadMs_ = nowMs() - from;
    }
    unsigned arrivalCount() const { return runtime_ ? nFrames_ : kArrive; }
    void arrivalFrame(unsigned n) {
        if (!runtime_) {
            updateModel(67u, bmw::ImageID(kCar + car_ * kCarStride + kArriveFirst + kArrive * arrivalStyle() + n));
            return;
        }
        if (n >= nFrames_) return;
        gImageUpdate(this, kFrameModel, &frames_[n]);
        if (!framesShown_) { setBoolProperty(this, kFrameComponent, 3u, true); framesShown_ = true; }
    }
    void endArrival() {   // the still car again: with frames from files it is under the frame component all along
        stillCar();
        if (framesShown_) { setBoolProperty(this, kFrameComponent, 3u, false); framesShown_ = false; }
    }
    void loadSettings() {
        FILE* f = fopen(kSettingsFile, "r");
        char line[80] = "";
        if (f) { if (!fgets(line, sizeof line, f)) line[0] = 0; fclose(f); }
        car_ = keyValue(line, "car=", 0u, 0u, kMaxCars - 1u);
        if (car_ >= pictures_) car_ = 0u;
        style_ = keyValue(line, "arrival=", defaultStyle_, 0u, kOff);
        if (!hasStyle(style_)) style_ = hasStyle(defaultStyle_) ? defaultStyle_ : kOff;   // a style no longer installed
        remember_ = keyValue(line, "remember=", 0u, 0u, 1u);
        last_ = keyValue(line, "last=", kAuto, kAuto, kClosed);
    }
    void saveSettings() {
        FILE* f = fopen(kSettingsFile, "w");
        if (f) { fprintf(f, "car=%u arrival=%u remember=%u last=%u\n", car_, style_, remember_, last_); fclose(f); }
    }
    void radios() {   // the lists' marks
        for (unsigned i = 0; i < pictures_ && pictures_ > 1u; ++i) updateModel(kPictureRadio + i, i == car_);
        if (EXHAUST_FLAP_ARRIVAL)   // a build without arrivals has no Arrival list
            for (unsigned s = 0; s < kStyles; ++s)   // the list has the installed styles and Off
                if (hasStyle(s)) updateModel(kStyleRadio + s, s == style_);
        for (unsigned r = 0; r < 2u; ++r) updateModel(kRememberRadio + r, r == remember_);
    }
    // A choice is made on the list page, and the combined action brings the flap page back: show the choice from the
    // start there (the arrival, or the still picture and the accent fading in).
    void picked() { saveSettings(); radios(); rest(); }
    template <unsigned N> bool onCar(const bmw::Parcel&) { if (N < pictures_) { car_ = N; picked(); } return true; }
    template <unsigned S> bool onStyle(const bmw::Parcel&) { style_ = S; picked(); return true; }
    template <unsigned R> bool onRemember(const bmw::Parcel&) {
        remember_ = R;
        if (!R) restore_ = kAuto;
        saveSettings();
        radios();
        return true;
    }
    void rest() {   // the page is gone: the car back to the start of its arrival, no accent
        ++anim_;   // ends a fade still running
        nRuns_ = run_ = frame_ = 0;
        pulsing_ = false;
        resting_ = true;
        arriving_ = false;
        if (runtime_ || !arrives()) endArrival();
        if (arrives() && runtime_) postEvent(kPreload, anim_, 50u);   // reads the frames, then shows the first
        else if (arrives()) arrivalFrame(0u);
        accent(kNone);
        otherAccentsOff();
    }
    void preload() {   // after rest(), off the caller's path: the frames into memory, the first one on screen
        loadFrames();
        if (resting_ && arrives() && arrivalCount()) arrivalFrame(0u);
    }
    void arrive() {
        ++anim_;
        nRuns_ = run_ = frame_ = 0;
        pulsing_ = false;
        loadFrames();   // already there unless the page came up within 50 ms of rest()
        accent(kNone);
        if (!arrivalCount()) { endArrival(); transition(kAuto); return; }   // no frames: the still picture
        arriving_ = true;
        arriveStart_ = nowMs();
        arriveShown_ = kMaxFrames;
        drawn_ = drawMs_ = drawMaxMs_ = 0;
        tick();
    }
    void arrivalDone() {   // what the last arrival took, for the tool's Status
        FILE* note = fopen("/dev/shmem/idd-" EXHAUST_FLAP_APP "-arrival", "w");
        if (!note) return;
        fprintf(note, "arrival: %u of %u frames shown in %u ms; handing a frame over took %u ms on average, %u at most; "
                      "reading them took %u ms\n", drawn_, arrivalCount(), nowMs() - arriveStart_,
                drawn_ ? drawMs_ / drawn_ : 0u, drawMaxMs_, loadMs_);
        fclose(note);
    }
    unsigned fullOf(unsigned mode) const { return mode == kOpen || mode == kClosed ? kFadeFirst[mode] + fade_ - 1u : kNone; }
    // Fade the accent from `from` (open/closed/none) to the current state: the old one out, then the new one in.
    void transition(unsigned from) {
        if (arriving_) return;   // the arrival ends with the fade from the plain car to whatever the state is then
        ++anim_;
        nRuns_ = run_ = frame_ = 0;
        pulsing_ = false;
        if ((from == kOpen || from == kClosed) && from != current_) {
            Run r = {kFadeFirst[from] + fade_ - 1u, fade_, -1}; runs_[nRuns_++] = r;
        }
        if ((current_ == kOpen || current_ == kClosed) && from != current_) {
            Run r = {kFadeFirst[current_], fade_, 1}; runs_[nRuns_++] = r;
        }
        tick();
    }
    void tick() {
        if (arriving_) {   // the frame that is due now; a late one is skipped, so the arrival always takes the same time
            const unsigned due = (nowMs() - arriveStart_) / arriveMs_;
            if (due < arrivalCount()) {
                if (due != arriveShown_) {
                    const unsigned from = nowMs();
                    arrivalFrame(due);
                    const unsigned took = nowMs() - from;
                    arriveShown_ = due; ++drawn_; drawMs_ += took;
                    if (took > drawMaxMs_) drawMaxMs_ = took;
                }
                const unsigned elapsed = nowMs() - arriveStart_, next = (due + 1u) * arriveMs_;
                postEvent(kAnim, anim_, next > elapsed + 2u ? next - elapsed : 2u);
                return;
            }
            arriving_ = false;
            arrivalDone();
            endArrival();
            transition(kAuto);
            return;
        }
        if (run_ < nRuns_) {
            const Run& r = runs_[run_];
            accent(static_cast<unsigned>(static_cast<int>(r.first) + r.step * static_cast<int>(frame_)));
            if (++frame_ >= r.count) { ++run_; frame_ = 0; }
            postEvent(kAnim, anim_, frameMs_);
            return;
        }
        if (!pulsing_) accent(fullOf(current_));
        if (current_ == kOpen && pulseOn_ && focused_) {   // the open glow breathes while the page is shown
            if (!pulsing_) { pulsing_ = true; pulseAt_ = 0u; pulseDir_ = 1; }
            else {
                accent(kPulseFirst + pulseAt_);
                if (pulseAt_ >= pulse_ - 1u) pulseDir_ = -1;
                else if (pulseAt_ == 0u && pulseDir_ < 0) pulseDir_ = 1;
                pulseAt_ = static_cast<unsigned>(static_cast<int>(pulseAt_) + pulseDir_);
            }
            postEvent(kAnim, anim_, pulseMs_);
        } else pulsing_ = false;
    }
    bool busy() const { return pipe_ >= 0 || child_ > 0; }
    void refresh() {
        unsigned mode = holdMode();
        if (mode == current_) return;
        unsigned previous = current_;
        current_ = mode;
        describe();
        transition(previous);
    }
    void reap() {
        if (child_ <= 0) return;
        pid_t ended = waitpid(child_, 0, WNOHANG);
        if (ended == child_ || (ended < 0 && errno == ECHILD)) child_ = -1;
    }
    void stopWorker() {
        ++generation_;
        if (pipe_ >= 0) { close(pipe_); pipe_ = -1; }
        reap();
        if (child_ > 0) kill(child_, SIGTERM);
    }
    bool runWorker(const char* const* args) {   // the worker with its stdout on a pipe; false when it cannot start
        ++generation_;
        int channel[2];
        if (pipe(channel) < 0) return false;
        if (fcntl(channel[0], F_SETFL, O_NONBLOCK) >= 0 &&
            fcntl(channel[0], F_SETFD, FD_CLOEXEC) >= 0 && fcntl(channel[1], F_SETFD, FD_CLOEXEC) >= 0)
            child_ = launch(args, channel[1]);
        close(channel[1]);
        if (child_ < 0) { close(channel[0]); return false; }
        pipe_ = channel[0];
        used_ = 0;
        return true;
    }
    void probe() {   // is the DME answering? (read only)
        reap();
        if (busy()) return;
        sinceProbe_ = 0;
        const DiagnosticGateway gateway(kGatewayFile);
        const char* args[] = {kWorker, "--host", gateway.host(), "--read", 0};
        if (!runWorker(args)) return;
        requested_ = kProbe;
        postPoll();
    }
    void probed() {   // the probe's line: "read 60FD: <bytes>", "... refused by DME (NRC xx)", "...: no DME reply", ...
        if (strstr(result_, "no DME reply") || strstr(result_, "gateway unavailable")) setIgnition(kIgnOff);
        else if (strstr(result_, "read 60FD")) setIgnition(kIgnOn);   // data or a refusal: the DME is awake
        // anything else ("Diagnostics busy"): unchanged, the next probe decides
        if (ignition_ == kIgnOn && restore_ != kAuto) {   // the remembered choice, now that the DME answers
            const unsigned mode = restore_;
            restore_ = kAuto;
            if (holdMode() == kAuto) start(mode);   // not over a hold that is already running
        }
    }
    bool start(unsigned mode) {
        reap();
        if (busy()) {   // one request at a time; a press during a probe runs right after it
            if (requested_ == kProbe) pending_ = mode + 1u;
            return true;
        }
        if (ignition_ == kIgnOff) { status(kTurnOn); turnOnShown_ = true; probe(); return true; }
        const char argument[] = {static_cast<char>('0' + mode), 0};
        const DiagnosticGateway gateway(kGatewayFile);
        // Remember on: the hold keeps asking for kLinger after the DME went silent, so a short stop gets the flap back
        const char* args[] = {kWorker, "--host", gateway.host(), "--flap", argument,
                              remember_ ? "--linger" : 0, remember_ ? kLinger : 0, 0};
        if (!runWorker(args)) {
            status("Could not start the flap request");
            return true;
        }
        requested_ = mode;
        ++clearTag_;   // an older result's clear must not wipe this request's line
        status(mode == kAuto ? "Handing the flap back to the DME..." :
               mode == kOpen ? "Opening the flap..." : "Closing the flap...");
        postPoll();
        return true;
    }
    bool onAuto(const bmw::Parcel&) { restore_ = kAuto; return start(kAuto); }   // a press replaces what was remembered
    bool onToggle(const bmw::Parcel&) { restore_ = kAuto; return start(current_ == kOpen ? kClosed : kOpen); }
    bool onFocus(const bmw::Parcel& payload) {
        bool focused;
        if (!payload.readBool(focused)) return true;
        focused_ = focused;
        ++beat_;
        if (!focused) {   // a popup also takes the focus: only after kRestMs away does the car go back to its start
            postEvent(kRest, beat_, kRestMs);
            return true;
        }
        readAnimation();
        if (!busy()) current_ = holdMode();
        describe();
        probe();
        if (resting_) {
            resting_ = false;
            if (arrives()) arrive();
            else { accent(kNone); endArrival(); transition(kAuto); }   // the plain car, then the state's accent fades in
        } else if (arriving_) {
            ++anim_;   // back within kRestMs: carry on where it stopped, on a fresh chain
            tick();
        } else {
            transition(current_);   // back from a popup: no fade, the open glow breathes again
        }
        postEvent(kBeat, beat_, kBeatMs);
        return true;
    }

public:
    ExhaustFlap(bmw::IDispatcher& d, bmw::BasicString<char> name, unsigned maj, unsigned min,
                bmw::RHMIInterfaceVersion version, const bmw::Bundle& cfg, const bmw::Bundle& res)
        : PluginApp(d, name, maj, min, version, cfg, res), child_(-1), pipe_(-1),
          generation_(0), used_(0), requested_(kAuto), current_(kUnknown), focused_(false), beat_(0),
          anim_(0), nRuns_(0), run_(0), frame_(0), pulsing_(false), pulseDir_(1), pulseAt_(0),
          frameMs_(40), pulseMs_(110), arriveMs_(80), autoOff_(1), pictures_(1), defaultStyle_(0), fade_(kFade),
          pulse_(kPulse), pulseOn_(true),
          car_(0), style_(0), remember_(0), last_(kAuto), restore_(kAuto), restoreLeft_(0), arriving_(false),
          arriveStart_(0), arriveShown_(kMaxFrames), arriveFrames_(kArrive), nFrames_(0), framesCar_(0), framesStyle_(0),
          drawn_(0), drawMs_(0), drawMaxMs_(0), loadMs_(0), resting_(true), ignition_(kIgnUnknown),
          sinceProbe_(0), pending_(0), turnOnShown_(false), clearTag_(0), runtime_(false), framesShown_(false) {
        styleMask_[0] = styleMask_[1] = styleMask_[2] = styleMask_[3] = 0u;
    }
    virtual ~ExhaustFlap() { stopWorker(); freeFrames(); }
    virtual bool onFinalize() { stopWorker(); freeFrames(); return true; }
    virtual bool onInit() {
        stopWorker();
        typedef bmw::Delegate<bool, const bmw::Parcel&> Action;
        Action action;
        action.m_obj = this;
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onAuto>;
        addHandler(25u, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onToggle>;
        addHandler(26u, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onCar<0u> >;
        addHandler(kCarAction, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onCar<1u> >;
        addHandler(kCarAction + 1u, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onCar<2u> >;
        addHandler(kCarAction + 2u, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onCar<3u> >;
        addHandler(kCarAction + 3u, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onStyle<0u> >;
        addHandler(kStyleAction, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onStyle<1u> >;
        addHandler(kStyleAction + 1u, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onStyle<2u> >;
        addHandler(kStyleAction + 2u, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onStyle<3u> >;
        addHandler(kStyleAction + 3u, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onStyle<4u> >;
        addHandler(kStyleAction + 4u, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onRemember<0u> >;
        addHandler(kRememberAction, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onRemember<1u> >;
        addHandler(kRememberAction + 1u, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onFocus>;
        addHandler(kPage, 1u, action);   // HMI event 1: focus of the page, payload bool
        current_ = holdMode();
        readAnimation();
        describe();
        status("");
        loadSettings();
        radios();
        rest();
        if (child_ > 0) postPoll();
        // Remember: a start without a running hold applies the last confirmed choice once the DME answers
        if (remember_ && last_ != kAuto && current_ == kAuto) {
            restore_ = last_;
            restoreLeft_ = kRestoreForMs;
            postEvent(kRestore, 0u, 3000u);
        }
        return true;
    }
    virtual bool invokeDataUpdate(unsigned key, const bmw::Parcel& data) {
        if (key != kPoll && key != kClear && key != kBeat && key != kAnim && key != kRest && key != kRestore && key != kPreload)
            return PluginApp::invokeDataUpdate(key, data);
        unsigned tag;
        if (!data.readUInt32(tag)) return false;
        if (key == kRest) { if (tag == beat_ && !focused_) rest(); return true; }
        if (key == kPreload) { if (tag == anim_) preload(); return true; }
        if (key == kRestore) {   // after a start: ask the DME until it answers (probed() then applies the choice)
            if (restore_ == kAuto || !remember_) return true;
            if (restoreLeft_ <= kRestoreMs) { restore_ = kAuto; return true; }   // the ignition never came on: leave it
            restoreLeft_ -= kRestoreMs;
            if (!busy()) probe();
            postEvent(kRestore, 0u, kRestoreMs);
            return true;
        }
        if (key == kAnim) { if (tag == anim_ && (focused_ || run_ < nRuns_)) tick(); return true; }
        if (key == kBeat) {
            if (tag != beat_ || !focused_) return true;   // an old chain, or the page is gone
            if (!busy()) refresh();
            sinceProbe_ += kBeatMs;
            if (sinceProbe_ >= (ignition_ == kIgnOff ? kProbeOffMs : kProbeOnMs)) probe();
            postEvent(kBeat, beat_, kBeatMs);
            return true;
        }
        if (key == kClear) { if (tag == clearTag_ && ignition_ != kIgnOff) status(""); return true; }
        if (tag != generation_) return true;
        if (pipe_ >= 0) {
            ssize_t n = read(pipe_, result_ + used_, sizeof result_ - 1 - used_);
            if (n > 0) used_ += static_cast<size_t>(n);
            else if (n == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
                close(pipe_);
                pipe_ = -1;
                while (used_ && (result_[used_-1] == '\n' || result_[used_-1] == '\r')) --used_;
                result_[used_] = 0;
                if (requested_ == kProbe) {
                    probed();
                } else if (!strncmp(result_, "Confirmed: Exhaust ", 19)) {
                    setIgnition(kIgnOn);
                    if (requested_ != last_) { last_ = requested_; saveSettings(); }   // what Remember applies after a start
                    unsigned previous = current_;
                    current_ = requested_;
                    describe();
                    transition(previous);
                    status("");
                } else {
                    status(used_ ? result_ : "No result from the flap worker.");
                    current_ = kUnknown;
                    refresh();
                    if (strstr(result_, "no DME reply")) setIgnition(kIgnOff);
                    postEvent(kClear, ++clearTag_, 8000u);
                }
            }
        }
        reap();
        if (busy()) postPoll();
        else if (pending_) { const unsigned mode = pending_ - 1u; pending_ = 0; start(mode); }
        return true;
    }
};
}   // namespace

extern "C" {
PluginAppInfo pluginAppInfo = {1, EXHAUST_FLAP_APP, "owner-development", 1,
                               create_app<ExhaustFlap>, destroy_app};
}
