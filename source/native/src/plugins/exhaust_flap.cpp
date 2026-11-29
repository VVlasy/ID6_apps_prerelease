// Standalone Exhaust Flap menu: My Vehicle -> Exhaust Flap. Three tiles, Auto / Open / Closed, drive the
// same worker as MHD+ Suite's flap page. The worker holds Open and Closed by re-sending; Auto releases.
// Framework use is limited to what mhd_maps.cpp already uses, so the exported symbols are the same.
#include "plugin_factory.h"
#include "diagnostic_worker.h"
#include "diagnostic_gateway.h"
#include <stdio.h>
#include <sys/wait.h>

namespace {
const unsigned kPoll = 0x45584850u;    // 'EXHP', private to this app
const unsigned kClear = 0x45584843u;   // 'EXHC'
const char kWorker[] = "/var/opt/hmi/data/ID5/Plugins/ExhaustFlap/exhaust-flap-worker-qnx";
const char kGatewayFile[] = "/var/opt/hmi/data/ID5/Plugins/ExhaustFlap/gateway-ip.txt";
const unsigned kNone = 3u;
}

class ExhaustFlap : public bmw::PluginApp {
    pid_t child_;
    int pipe_;
    unsigned generation_;
    char result_[128];
    size_t used_;
    unsigned requested_;   // 0 auto, 1 open, 2 closed, kNone

    void status(const char* value) { updateModel(51u, bmw::BasicString<char>(value)); }
    // Tile art: even image id = resting, odd = selected. Open 56200/1, Auto 56202/3, Closed 56204/5.
    void tiles(unsigned selected) {
        updateModel(66u, bmw::ImageID(selected == 1u ? 56201u : 56200u));
        updateModel(67u, bmw::ImageID(selected == 0u ? 56203u : 56202u));
        updateModel(68u, bmw::ImageID(selected == 2u ? 56205u : 56204u));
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
    void postEvent(unsigned key, unsigned delay) {
        bmw::Parcel data;
        data.writeUInt32(key);
        data.writeUInt32(generation_);
        post(bmw::Message(0x40000003u, data), delay);
    }
    void postPoll() { postEvent(kPoll, 100u); }

    template <unsigned Mode> bool select(const bmw::Parcel&) {
        reap();
        if (pipe_ >= 0 || child_ > 0) return true;   // one request at a time; the worker returns in well under a second
        ++generation_;
        int channel[2];
        if (pipe(channel) < 0) { status("Could not start the flap request"); return true; }
        const char argument[] = {static_cast<char>('0' + Mode), 0};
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
        requested_ = Mode;
        status(Mode == 0u ? "Handing the flap back to the DME..." :
               Mode == 1u ? "Opening the flap..." : "Closing the flap...");
        postPoll();
        return true;
    }

public:
    ExhaustFlap(bmw::IDispatcher& d, bmw::BasicString<char> name, unsigned maj, unsigned min,
                bmw::RHMIInterfaceVersion version, const bmw::Bundle& cfg, const bmw::Bundle& res)
        : PluginApp(d, name, maj, min, version, cfg, res), child_(-1), pipe_(-1),
          generation_(0), used_(0), requested_(kNone) {}
    virtual ~ExhaustFlap() { stopWorker(); }
    virtual bool onFinalize() { stopWorker(); return true; }
    virtual bool onInit() {
        stopWorker();
        typedef bmw::Delegate<bool, const bmw::Parcel&> Action;
        Action action;
        action.m_obj = this;
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::select<0> >;
        addHandler(25u, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::select<1> >;
        addHandler(26u, action);
        action.m_exec = &Action::execImpl<ExhaustFlap, &ExhaustFlap::select<2> >;
        addHandler(27u, action);
        status("Open and Closed are held until you choose Auto.");
        tiles(kNone);
        if (child_ > 0) postPoll();
        return true;
    }
    virtual bool invokeDataUpdate(unsigned key, const bmw::Parcel& data) {
        if (key != kPoll && key != kClear) return PluginApp::invokeDataUpdate(key, data);
        unsigned generation;
        if (!data.readUInt32(generation)) return false;
        if (generation != generation_) return true;
        if (key == kClear) { status("Open and Closed are held until you choose Auto."); return true; }
        if (pipe_ >= 0) {
            ssize_t n = read(pipe_, result_ + used_, sizeof result_ - 1 - used_);
            if (n > 0) used_ += static_cast<size_t>(n);
            else if (n == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
                close(pipe_);
                pipe_ = -1;
                while (used_ && (result_[used_-1] == '\n' || result_[used_-1] == '\r')) --used_;
                result_[used_] = 0;
                if (!strncmp(result_, "Confirmed: Exhaust ", 19)) {
                    tiles(requested_);
                    status(requested_ == 0u ? "Confirmed: the DME controls the flap again." :
                           requested_ == 1u ? "Confirmed: open, held until Auto." :
                                              "Confirmed: closed, held until Auto. Hands back above 4000 rpm.");
                    postEvent(kClear, 6000u);
                } else {
                    status(used_ ? result_ : "No result from the flap worker.");
                }
            }
        }
        reap();
        if (pipe_ >= 0 || child_ > 0) postPoll();
        return true;
    }
};

extern "C" {
PluginAppInfo pluginAppInfo = {1, "ExhaustFlap", "owner-development", 1,
                               create_app<ExhaustFlap>, destroy_app};
}
