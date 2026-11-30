// Standalone Exhaust Flap menu: My Vehicle -> Exhaust Flap, laid out like iDrive 6's own mode pages (the eDRIVE mode
// page): a coloured state title, two description lines, the buttons (Open or Close, Auto) on the left, and the car on
// the right. When the page opens the car arrives with the HMI's dolly-zoom fade (12 frames, 80 ms each); a confirmed
// state change fades an accent bar in under the car (6 frames); Auto fades it out again. The arrival's frame count
// and pace come from animation.txt next to the plugin, so the tool can tune them without a rebuild. The buttons drive the same
// worker as MHD+ Suite's flap page; the hold's state file is read on focus and every 2 s while the page is shown.
// Framework use is limited to calls the other iDriveDeck plugins already make, so the imported symbols are the same.
#include "plugin_factory.h"
#include "diagnostic_worker.h"
#include "diagnostic_gateway.h"
#include <stdio.h>
#include <sys/wait.h>

namespace {
const unsigned kPoll = 0x45584850u;    // 'EXHP', private to this app
const unsigned kClear = 0x45584843u;   // 'EXHC'
const unsigned kBeat = 0x45584842u;    // 'EXHB'
const unsigned kAnim = 0x45584841u;    // 'EXHA'
const char kWorker[] = "/var/opt/hmi/data/ID5/Plugins/ExhaustFlap/exhaust-flap-worker-qnx";
const char kGatewayFile[] = "/var/opt/hmi/data/ID5/Plugins/ExhaustFlap/gateway-ip.txt";
const char kHoldFile[] = "/dev/shmem/idd-exhaust-hold";   // written by the worker's hold
enum { kAuto = 0, kOpen = 1, kClosed = 2, kUnknown = 3 };
const unsigned kPage = 100u;
const unsigned kBeatMs = 2000u;
const char kAnimFile[] = "/var/opt/hmi/data/ID5/Plugins/ExhaustFlap/animation.txt";   // "frames=24 frame_ms=40"
// image ids (ExhaustFlap_ALL_Images.zip): titles, the car's arrival, the car's states, the accent fades
const unsigned kTitle[4] = {56342u, 56340u, 56341u, 56343u};        // auto, open, closed, unknown
const unsigned kStill[4] = {56370u, 56371u, 56372u, 56373u};
const unsigned kArriveFirst = 56400u, kArriveMax = 48u;
const unsigned kAccentFirst[3] = {0u, 56380u, 56386u}, kAccentCount = 6u;   // open, closed
}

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
    unsigned frameId_;     // next frame to show
    int framesLeft_, step_;
    unsigned finalId_;
    unsigned arriveCount_, frameMs_;   // from animation.txt: how many arrival frames the image zip holds, and the pace

    void readAnimation() {
        FILE* f = fopen(kAnimFile, "r");
        char line[120];
        unsigned frames, ms;
        arriveCount_ = 24u; frameMs_ = 40u;
        if (!f) return;
        if (fgets(line, sizeof line, f) && sscanf(line, "frames=%u frame_ms=%u", &frames, &ms) == 2) {
            if (frames >= 2u && frames <= kArriveMax) arriveCount_ = frames;
            if (ms >= 16u && ms <= 500u) frameMs_ = ms;
        }
        fclose(f);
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
    void status(const char* value) { updateModel(51u, bmw::BasicString<char>(value)); }
    void describe() {
        const char* line1 = current_ == kOpen ? "Exhaust flap held open." :
                            current_ == kClosed ? "Exhaust flap held closed." :
                            current_ == kAuto ? "Engine control decides." : "Reading the flap state.";
        const char* line2 = current_ == kOpen ? "Full sound at every load." :
                            current_ == kClosed ? "Quiet until 4000 rpm, then handed back." :
                            current_ == kAuto ? "The flap follows load and drive mode." : "";
        updateModel(66u, bmw::ImageID(kTitle[current_ & 3u]));
        updateModel(53u, bmw::BasicString<char>(line1));
        updateModel(54u, bmw::BasicString<char>(line2));
        updateModel(52u, bmw::BasicString<char>(current_ == kOpen ? "Close" : "Open"));
    }
    void postEvent(unsigned key, unsigned tag, unsigned delay) {
        bmw::Parcel data;
        data.writeUInt32(key);
        data.writeUInt32(tag);
        post(bmw::Message(0x40000003u, data), delay);
    }
    void postPoll() { postEvent(kPoll, generation_, 100u); }
    // Show a run of frames, then the final image. step -1 plays a run backwards from its last frame.
    void play(unsigned first, unsigned count, int step, unsigned finalId) {
        ++anim_;
        frameId_ = step > 0 ? first : first + count - 1u;
        framesLeft_ = static_cast<int>(count);
        step_ = step;
        finalId_ = finalId;
        tick();
    }
    void tick() {
        if (framesLeft_ <= 0) { updateModel(67u, bmw::ImageID(finalId_)); return; }
        updateModel(67u, bmw::ImageID(frameId_));
        frameId_ = static_cast<unsigned>(static_cast<int>(frameId_) + step_);
        --framesLeft_;
        postEvent(kAnim, anim_, frameMs_);
    }
    void showStill() { ++anim_; framesLeft_ = 0; updateModel(67u, bmw::ImageID(kStill[current_ & 3u])); }
    bool busy() const { return pipe_ >= 0 || child_ > 0; }
    void refresh() {
        unsigned mode = holdMode();
        if (mode == current_) return;
        current_ = mode;
        describe();
        showStill();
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
    bool start(unsigned mode) {
        reap();
        if (busy()) return true;   // one request at a time; the worker returns in well under a second
        ++generation_;
        int channel[2];
        if (pipe(channel) < 0) { status("Could not start the flap request"); return true; }
        const char argument[] = {static_cast<char>('0' + mode), 0};
        const DiagnosticGateway gateway(kGatewayFile);
        const char* args[] = {kWorker, "--host", gateway.host(), "--flap", argument, 0};
        if (fcntl(channel[0], F_SETFL, O_NONBLOCK) >= 0 &&
            fcntl(channel[0], F_SETFD, FD_CLOEXEC) >= 0 && fcntl(channel[1], F_SETFD, FD_CLOEXEC) >= 0)
            child_ = launch(args, channel[1]);
        close(channel[1]);
        if (child_ < 0) {
            close(channel[0]);
            status("Could not start the flap request");
            return true;
        }
        pipe_ = channel[0];
        used_ = 0;
        requested_ = mode;
        status(mode == kAuto ? "Handing the flap back to the DME..." :
               mode == kOpen ? "Opening the flap..." : "Closing the flap...");
        postPoll();
        return true;
    }
    bool onAuto(const bmw::Parcel&) { return start(kAuto); }
    bool onToggle(const bmw::Parcel&) { return start(current_ == kOpen ? kClosed : kOpen); }
    bool onFocus(const bmw::Parcel& payload) {
        bool focused;
        if (!payload.readBool(focused)) return true;
        focused_ = focused;
        if (!focused) return true;
        ++beat_;
        if (!busy()) { current_ = holdMode(); describe(); }
        readAnimation();
        play(kArriveFirst, arriveCount_, 1, kStill[current_ & 3u]);   // the car arrives, as on the HMI's own pages
        postEvent(kBeat, beat_, kBeatMs);
        return true;
    }

public:
    ExhaustFlap(bmw::IDispatcher& d, bmw::BasicString<char> name, unsigned maj, unsigned min,
                bmw::RHMIInterfaceVersion version, const bmw::Bundle& cfg, const bmw::Bundle& res)
        : PluginApp(d, name, maj, min, version, cfg, res), child_(-1), pipe_(-1),
          generation_(0), used_(0), requested_(kAuto), current_(kUnknown), focused_(false), beat_(0),
          anim_(0), frameId_(0), framesLeft_(0), step_(1), finalId_(0), arriveCount_(24), frameMs_(40) {}
    virtual ~ExhaustFlap() { stopWorker(); }
    virtual bool onFinalize() { stopWorker(); return true; }
    virtual bool onInit() {
        stopWorker();
        typedef bmw::Delegate<bool, const bmw::Parcel&> Action;
        Action action;
        action.m_obj = this;
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onAuto>;
        addHandler(25u, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onToggle>;
        addHandler(26u, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::onFocus>;
        addHandler(kPage, 1u, action);   // HMI event 1: focus of the page, payload bool
        current_ = holdMode();
        describe();
        status("");
        updateModel(67u, bmw::ImageID(56350u));   // no car until the page is shown
        if (child_ > 0) postPoll();
        return true;
    }
    virtual bool invokeDataUpdate(unsigned key, const bmw::Parcel& data) {
        if (key != kPoll && key != kClear && key != kBeat && key != kAnim) return PluginApp::invokeDataUpdate(key, data);
        unsigned tag;
        if (!data.readUInt32(tag)) return false;
        if (key == kAnim) { if (tag == anim_) tick(); return true; }
        if (key == kBeat) {
            if (tag != beat_ || !focused_) return true;   // an old chain, or the page is gone
            if (!busy()) refresh();
            postEvent(kBeat, beat_, kBeatMs);
            return true;
        }
        if (tag != generation_) return true;
        if (key == kClear) { status(""); return true; }
        if (pipe_ >= 0) {
            ssize_t n = read(pipe_, result_ + used_, sizeof result_ - 1 - used_);
            if (n > 0) used_ += static_cast<size_t>(n);
            else if (n == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
                close(pipe_);
                pipe_ = -1;
                while (used_ && (result_[used_-1] == '\n' || result_[used_-1] == '\r')) --used_;
                result_[used_] = 0;
                if (!strncmp(result_, "Confirmed: Exhaust ", 19)) {
                    unsigned previous = current_;
                    current_ = requested_;
                    describe();
                    if (current_ == kOpen || current_ == kClosed)
                        play(kAccentFirst[current_], kAccentCount, 1, kStill[current_]);          // accent fades in
                    else if (previous == kOpen || previous == kClosed)
                        play(kAccentFirst[previous], kAccentCount, -1, kStill[kAuto]);           // accent fades out
                    else showStill();
                    status("");
                } else {
                    status(used_ ? result_ : "No result from the flap worker.");
                    current_ = kUnknown;
                    refresh();
                    postEvent(kClear, generation_, 8000u);
                }
            }
        }
        reap();
        if (busy()) postPoll();
        return true;
    }
};

extern "C" {
PluginAppInfo pluginAppInfo = {1, "ExhaustFlap", "owner-development", 1,
                               create_app<ExhaustFlap>, destroy_app};
}
