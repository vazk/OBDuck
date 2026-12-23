// A complete provisioning device on the host, behind a pseudo-terminal.
//
// This is the same code a Hub or Gauge runs: the real ProductSession, Dispatcher, FlashStagingStore,
// UsbBundleActivator and ConfigStore, the real SHA-256 and dictionary parser. Only the flash
// is simulated (in memory, and it survives this process's "reboots") and only the USB is a
// pty, where the Console's serial code can open it by path. It exists so the real
// command-line tool can be driven against the real firmware with no board attached:
// tools/provision_e2e.test in app_console does exactly that.
//
// A reboot here means rebuilding every object from flash and presenting a fresh pty at the
// same path, which is what re-enumeration looks like from the Console: the port goes away and
// comes back. Because a real reboot resets the USB too, this drops the connection even for a
// clean restart after commit.
//
//   provision_device_sim --link <path> [--role gauge|hub]
//                        [--cut-at-offset N] [--cut disconnect|reboot] [--settle-ms N]
//
// --cut-at-offset triggers once, on the first chunk whose completion reaches byte N, and is
// how a test injects a cable bump (disconnect) or a power cut (reboot) mid-transfer.
// --settle-ms is the gap between the commit response and the restart (default 150, as the
// firmware's pump; 0 models a restart that outruns the response, losing it to the host).

#include "provisioning_test_support.hpp"

#include "obduck/provisioning/buffered_digest.hpp"
#include "obduck/provisioning/config_store.hpp"
#include "obduck/provisioning/device_state.hpp"
#include "obduck/provisioning/staging_store.hpp"
#include "obduck/provisioning/usb_activator.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_transport/product_session.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace obduck;
using namespace obduck::provisioning::test_support;

namespace {

constexpr std::size_t MAX_BUNDLE = obduck_provisioning_ProvisioningBundle_size;
constexpr std::size_t STAGING_BYTES = FLASH_SECTOR + 3 * FLASH_SECTOR;
constexpr int POLL_MS = 10;

volatile sig_atomic_t stop_requested = 0;

void on_signal(int) {
    stop_requested = 1;
}

// The pty master, where the "host" (the Console's serial code) has the slave.
class PtyLink {
public:
    PtyLink() {
        master_ = posix_openpt(O_RDWR | O_NOCTTY);
        if (master_ < 0 || grantpt(master_) != 0 || unlockpt(master_) != 0) {
            std::perror("pty");
            std::exit(1);
        }
        slave_path_ = ptsname(master_);
        // Raw from the moment it exists: the Console's serial library sets this too, but
        // there is a window before it does and a canonical-mode tty would eat 0x00.
        int slave = open(slave_path_.c_str(), O_RDWR | O_NOCTTY);
        if (slave >= 0) {
            termios settings{};
            tcgetattr(slave, &settings);
            cfmakeraw(&settings);
            tcsetattr(slave, TCSANOW, &settings);
            close(slave);
        }
        fcntl(master_, F_SETFL, fcntl(master_, F_GETFL) | O_NONBLOCK);
    }

    ~PtyLink() {
        if (master_ >= 0) {
            close(master_);
        }
    }

    PtyLink(const PtyLink&) = delete;
    PtyLink& operator=(const PtyLink&) = delete;

    int fd() const {
        return master_;
    }

    const std::string& slave_path() const {
        return slave_path_;
    }

private:
    int master_ = -1;
    std::string slave_path_;
};

class PtyOutput : public usb_transport::ByteOutput {
public:
    explicit PtyOutput(const PtyLink& link) : link_(link) {}

    bool queue(const uint8_t* bytes, std::size_t length) override {
        std::size_t written = 0;
        for (int retry = 0; retry < 200 && written < length; retry = retry + 1) {
            const ssize_t count = ::write(link_.fd(), bytes + written, length - written);
            if (count > 0) {
                written = written + static_cast<std::size_t>(count);
                continue;
            }
            if (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                return false;
            }
            usleep(1000);
        }
        return written == length;
    }

    void flush() override {}

private:
    const PtyLink& link_;
};

struct Flash {
    PowerBudget power;
    SimFlash staging{STAGING_BYTES, power};
    SimFlash slots{2 * SLOT_BYTES, power};
};

// Everything a boot rebuilds from flash.
struct Device {
    Flash& flash;
    SimSlots slots{flash.slots};
    std::vector<uint8_t> store_work = std::vector<uint8_t>(SLOT_BYTES, 0);
    std::vector<uint8_t> bundle_buffer = std::vector<uint8_t>(MAX_BUNDLE, 0);
    std::vector<uint8_t> digest_buffer = std::vector<uint8_t>(MAX_BUNDLE, 0);
    std::unique_ptr<provisioning::Bundle> decoded{new provisioning::Bundle()};
    GaugeDictionaryCheck dictionary;
    provisioning::FlashStagingStore staging{flash.staging, MAX_BUNDLE};
    provisioning::ConfigStore store{slots, store_work.data(), store_work.size()};
    provisioning::BufferedSha256Digest digest{digest_buffer.data(), digest_buffer.size()};
    std::unique_ptr<provisioning::UsbBundleActivator> activator;
    std::unique_ptr<usb_protocol::Dispatcher> dispatcher;

    Device(Flash& source, uint32_t kind, const char* hardware) : flash(source) {
        staging.boot();
        store.recover();

        provisioning::DeviceIdentity identity;
        identity.role = kind == usb_protocol::DEVICE_ROLE_GAUGE
                            ? static_cast<uint32_t>(obduck_ctl_DeviceRole_DEVICE_ROLE_GAUGE)
                            : static_cast<uint32_t>(obduck_ctl_DeviceRole_DEVICE_ROLE_HUB);
        identity.hardware = hardware;

        usb_protocol::DeviceState state;
        state.kind = kind;
        state.hardware_revision.assign(hardware);
        state.firmware_version.assign("host-sim");
        const uint8_t mac[6] = {0x02, 0x3c, 0x71, 0x11, 0x22, 0x33};
        state.factory_wifi_mac.assign(mac, sizeof(mac));
        provisioning::load_active_configuration(store, dictionary, identity, bundle_buffer.data(),
                                                bundle_buffer.size(), *decoded, state);

        activator.reset(new provisioning::UsbBundleActivator(store, dictionary, identity,
                                                             bundle_buffer.data(),
                                                             bundle_buffer.size(), *decoded));
        usb_protocol::DispatcherConfig config;
        config.origin = usb_protocol::TransportOrigin::LOCAL_USB;
        config.device = state;
        config.staging = &staging;
        config.digest = &digest;
        config.activator = activator.get();
        dispatcher.reset(new usb_protocol::Dispatcher(config));
    }
};

std::string flag_value(int argc, char** argv, const char* name, const char* fallback) {
    for (int index = 1; index + 1 < argc; index = index + 1) {
        if (std::strcmp(argv[index], name) == 0) {
            return argv[index + 1];
        }
    }
    return fallback == nullptr ? std::string() : std::string(fallback);
}

// Points the agreed path at the current slave, atomically, so a Console reopening it
// finds the new pty and never a half-replaced link.
void publish_link(const std::string& link_path, const std::string& slave_path) {
    const std::string temporary = link_path + ".tmp";
    unlink(temporary.c_str());
    if (symlink(slave_path.c_str(), temporary.c_str()) != 0 ||
        rename(temporary.c_str(), link_path.c_str()) != 0) {
        std::perror("publish link");
        std::exit(1);
    }
    std::printf("READY %s\n", slave_path.c_str());
    std::fflush(stdout);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string link_path = flag_value(argc, argv, "--link", nullptr);
    if (link_path.empty()) {
        std::fprintf(stderr, "usage: provision_device_sim --link <path> [--role gauge|hub] "
                             "[--cut-at-offset N] [--cut disconnect|reboot]\n");
        return 2;
    }
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);

    const std::string role = flag_value(argc, argv, "--role", "gauge");
    const uint32_t kind = role == "hub" ? usb_protocol::DEVICE_ROLE_HUB
                                        : usb_protocol::DEVICE_ROLE_GAUGE;
    const std::string hardware =
        flag_value(argc, argv, "--hardware", role == "hub" ? "obduck-hub-mvp" : GAUGE_HARDWARE);
    long cut_at = -1;
    {
        const std::string value = flag_value(argc, argv, "--cut-at-offset", nullptr);
        if (!value.empty()) {
            cut_at = std::strtol(value.c_str(), nullptr, 10);
        }
    }
    const std::string cut_kind = flag_value(argc, argv, "--cut", "disconnect");
    const int restart_settle_ms = std::atoi(flag_value(argc, argv, "--settle-ms", "150").c_str());

    Flash flash;
    unsigned boots = 0;

    while (stop_requested == 0) {
        boots = boots + 1;
        std::printf("BOOT %u\n", boots);
        std::fflush(stdout);

        Device device(flash, kind, hardware.c_str());
        PtyLink link;
        PtyOutput output(link);
        usb_transport::ProductSession session(*device.dispatcher, output);
        publish_link(link_path, link.slave_path());

        // One-shot fault plan, consumed on the boot where the cut fires.
        bool connected = false;
        bool reboot_now = false;
        bool drop_link = false;

        while (stop_requested == 0 && !reboot_now && !drop_link) {
            pollfd item{};
            item.fd = link.fd();
            item.events = POLLIN;
            const int ready = poll(&item, 1, POLL_MS);
            if (ready <= 0) {
                continue;
            }
            uint8_t buffer[1024];
            const ssize_t count = read(link.fd(), buffer, sizeof(buffer));
            if (count > 0) {
                if (!connected) {
                    connected = true;
                    session.set_connected(true);
                }
                session.receive(buffer, static_cast<std::size_t>(count));
                session.service();

                const bool at_cut =
                    cut_at >= 0 &&
                    static_cast<long>(device.dispatcher->staged_next_offset()) >= cut_at;
                if (at_cut) {
                    cut_at = -1;
                    if (cut_kind == "reboot") {
                        std::printf("CUT reboot\n");
                        std::fflush(stdout);
                        reboot_now = true;
                    } else {
                        std::printf("CUT disconnect\n");
                        std::fflush(stdout);
                        drop_link = true;
                    }
                }

                if (session.restart_due()) {
                    std::printf("RESTART revision %u\n", device.dispatcher->device().project_revision);
                    std::fflush(stdout);
                    // Matches the firmware's ProductPump: the response entered the queue, so
                    // a short settle before the reset lets the host actually read it. The
                    // reboot closing the pty is the port disappearing on the host side.
                    if (restart_settle_ms > 0) {
                        usleep(static_cast<useconds_t>(restart_settle_ms * 1000));
                    }
                    reboot_now = true;
                }
                continue;
            }
            if (count == 0 || (count < 0 && errno == EIO)) {
                // The Console closed the port. On Linux a master read with no slave open
                // gives EIO, on macOS it gives 0 with POLLHUP, and either way the next
                // open is a new connection.
                if (connected) {
                    connected = false;
                    session.set_connected(false);
                }
                usleep(POLL_MS * 1000);
                continue;
            }
        }

        if (drop_link) {
            // A cable bump: the pty goes away and comes back at the same path while the
            // device keeps running. The session sees the connection end.
            session.set_connected(false);
            continue;
        }
    }
    std::printf("EXIT\n");
    return 0;
}
