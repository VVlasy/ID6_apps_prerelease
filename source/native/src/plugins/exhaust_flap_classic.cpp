// Exhaust Flap Classic: My Vehicle -> Exhaust Flap Classic. A tailpipe glyph after BMW's M Sound Control pictogram,
// its sound arcs lit in the state's colour next to a small state word, two native text buttons (Open or Close, and
// Auto), and a status line. The arcs come in or go out frame by frame while a request runs. The buttons drive the same worker as MHD+ Suite's
// flap page. The worker holds Open and Closed by re-sending; Auto releases. The hold's
// state file is read when the page gets focus and every 2 s while it is shown, so the tiles follow the real hold,
// which also ends on its own (3 h, six failed cycles, a restart). Framework use is limited to calls the other
// iDriveDeck plugins already make, so the imported symbols are the same.
#include "plugin_factory.h"
#include "diagnostic_worker.h"
#include "diagnostic_gateway.h"
#include <stdio.h>
#include <sys/wait.h>

namespace {
const unsigned kPoll = 0x45584850u;    // 'EXHP', private to this app
const unsigned kClear = 0x45584843u;   // 'EXHC'
const unsigned kBeat = 0x45584842u;    // 'EXHB'
const char kWorker[] = "/var/opt/hmi/data/ID5/Plugins/ExhaustFlapClassic/exhaust-flap-worker-qnx";
const char kGatewayFile[] = "/var/opt/hmi/data/ID5/Plugins/ExhaustFlapClassic/gateway-ip.txt";
const char kHoldFile[] = "/dev/shmem/idd-exhaust-hold";   // written by the worker's hold
enum { kAuto = 0, kOpen = 1, kClosed = 2, kUnknown = 3 };
const unsigned kPage = 100u;
const unsigned kBeatMs = 2000u;
const unsigned kFrameBase = 56320u;    // ten frames: closed, arcs off (0) ... open, three arcs (9)
}

class ExhaustFlapClassic : public bmw::PluginApp {
    pid_t child_;
    int pipe_;
    unsigned generation_;
    char result_[128];
    size_t used_;
    unsigned requested_;   // mode of the request in flight
    unsigned current_;     // what the hold file says; kAuto when there is none
    bool focused_;
    unsigned beat_;        // heartbeat chain id: a tick from an earlier focus does nothing
    unsigned frame_;       // plate angle shown while animating, 0..9
    unsigned target_;      // where the animation is heading
    bool settle_;          // a result came in: show the state image once the plate has arrived

    // The hold file's first field. No file: no hold, the DME controls the flap.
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
    void stateText() {
        status(current_ == kOpen ? "Open, held until you choose Auto." :
               current_ == kClosed ? "Closed, held until you choose Auto. Hands back above 4000 rpm." :
               current_ == kAuto ? "Auto: the DME controls the flap." : "Hold state unknown.");
    }
    // The glyph with the plate in the state's colour and the state word: 56310 closed, 56311 open, 56312 auto, 56313 unknown.
    void tiles() {
        updateModel(66u, bmw::ImageID(current_ == kClosed ? 56310u : current_ == kOpen ? 56311u :
                                      current_ == kAuto ? 56312u : 56313u));
        updateModel(52u, bmw::BasicString<char>(current_ == kOpen ? "Close" : "Open"));   // the toggle button's text
        frame_ = target_ = frameOf(current_);
    }
    static unsigned frameOf(unsigned mode) { return mode == kClosed ? 0u : mode == kOpen ? 9u : 5u; }
    bool busy() const { return pipe_ >= 0 || child_ > 0 || frame_ != target_; }
    // One animation step per poll tick (100 ms): the plate turns toward the requested state.
    void animate() {
        if (frame_ == target_) {
            if (settle_) { settle_ = false; tiles(); }
            return;
        }
        frame_ += target_ > frame_ ? 1u : -1u;
        updateModel(66u, bmw::ImageID(kFrameBase + frame_));
    }
    void refresh() {
        unsigned mode = holdMode();
        if (mode == current_) return;
        current_ = mode;
        tiles();
        stateText();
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
    void postEvent(unsigned key, unsigned tag, unsigned delay) {
        bmw::Parcel data;
        data.writeUInt32(key);
        data.writeUInt32(tag);
        post(bmw::Message(0x40000003u, data), delay);
    }
    void postPoll() { postEvent(kPoll, generation_, 100u); }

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
        target_ = frameOf(mode);
        settle_ = false;
        status(mode == kAuto ? "Handing the flap back to the DME..." :
               mode == kOpen ? "Opening the flap..." : "Closing the flap...");
        postPoll();
        return true;
    }
    bool onAuto(const bmw::Parcel&) { return start(kAuto); }
    // The toggle goes to the other held state; from Auto (or unknown) it opens.
    bool onToggle(const bmw::Parcel&) { return start(current_ == kOpen ? kClosed : kOpen); }
    bool onFocus(const bmw::Parcel& payload) {
        bool focused;
        if (!payload.readBool(focused)) return true;
        focused_ = focused;
        if (!focused) return true;
        ++beat_;
        if (!busy()) { current_ = kUnknown; refresh(); }
        postEvent(kBeat, beat_, kBeatMs);
        return true;
    }

public:
    ExhaustFlapClassic(bmw::IDispatcher& d, bmw::BasicString<char> name, unsigned maj, unsigned min,
                bmw::RHMIInterfaceVersion version, const bmw::Bundle& cfg, const bmw::Bundle& res)
        : PluginApp(d, name, maj, min, version, cfg, res), child_(-1), pipe_(-1),
          generation_(0), used_(0), requested_(kAuto), current_(kUnknown), focused_(false), beat_(0),
          frame_(5), target_(5), settle_(false) {}
    virtual ~ExhaustFlapClassic() { stopWorker(); }
    virtual bool onFinalize() { stopWorker(); return true; }
    virtual bool onInit() {
        stopWorker();
        typedef bmw::Delegate<bool, const bmw::Parcel&> Action;
        Action action;
        action.m_obj = this;
        action.m_exec = &Action::execImpl<ExhaustFlapClassic, &ExhaustFlapClassic::onAuto>;
        addHandler(25u, action);
        action.m_exec = &Action::execImpl<ExhaustFlapClassic, &ExhaustFlapClassic::onToggle>;
        addHandler(26u, action);
        action.m_exec = &Action::execImpl<ExhaustFlapClassic, &ExhaustFlapClassic::onFocus>;
        addHandler(kPage, 1u, action);   // HMI event 1: focus of the page, payload bool
        current_ = kUnknown;
        refresh();
        if (child_ > 0) postPoll();
        return true;
    }
    virtual bool invokeDataUpdate(unsigned key, const bmw::Parcel& data) {
        if (key != kPoll && key != kClear && key != kBeat) return PluginApp::invokeDataUpdate(key, data);
        unsigned tag;
        if (!data.readUInt32(tag)) return false;
        if (key == kBeat) {
            if (tag != beat_ || !focused_) return true;   // an old chain, or the page is gone
            if (!busy()) refresh();
            postEvent(kBeat, beat_, kBeatMs);
            return true;
        }
        if (tag != generation_) return true;
        if (key == kClear) { stateText(); return true; }
        animate();
        if (pipe_ >= 0) {
            ssize_t n = read(pipe_, result_ + used_, sizeof result_ - 1 - used_);
            if (n > 0) used_ += static_cast<size_t>(n);
            else if (n == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
                close(pipe_);
                pipe_ = -1;
                while (used_ && (result_[used_-1] == '\n' || result_[used_-1] == '\r')) --used_;
                result_[used_] = 0;
                if (!strncmp(result_, "Confirmed: Exhaust ", 19)) {
                    current_ = requested_;
                    settle_ = true;   // the state image follows once the plate has turned all the way
                    status(requested_ == kAuto ? "Confirmed: the DME controls the flap again." :
                           requested_ == kOpen ? "Confirmed: open, held until Auto." :
                                                 "Confirmed: closed, held until Auto. Hands back above 4000 rpm.");
                    postEvent(kClear, generation_, 6000u);
                } else {
                    status(used_ ? result_ : "No result from the flap worker.");
                    current_ = holdMode();   // the worker ended any earlier hold before asking
                    target_ = frameOf(current_);
                    settle_ = true;          // the plate turns back, then the state image returns
                }
            }
        }
        reap();
        if (busy()) postPoll();
        return true;
    }
};

extern "C" {
PluginAppInfo pluginAppInfo = {1, "ExhaustFlapClassic", "owner-development", 1,
                               create_app<ExhaustFlapClassic>, destroy_app};
}
