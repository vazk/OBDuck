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
//   provision_device_sim --link <path> [--role gauge|hub|bridge]
//                        [--cut-at-offset N] [--cut disconnect|reboot] [--settle-ms N]
//                        [--hold-group N --hold-period-ms N --hold-ms N]
//
// --cut-at-offset triggers once, on the first chunk whose completion reaches byte N, and is
// how a test injects a cable bump (disconnect) or a power cut (reboot) mid-transfer.
// --settle-ms is the gap between the commit response and the restart (default 150, as the
// firmware's pump; 0 models a restart that outruns the response, losing it to the host).
//
// A PROVISIONED BRIDGE ALSO HEARS A HUB (MVP-PLAN.md step 4b). With --role bridge and an
// active configuration, a simulated Hub runs in the same process: rt_publisher, under the
// Bridge's own provisioned broadcast key and dictionary, into the Bridge's real radio_session
// and bridge_rx over link_loopback. Its TelemetryEvents go to a subscribed Console through the
// real dispatcher and session, which is what `provision_cli watch` reads. --hold-* holds one
// group stale on the Hub's simulated source. SIGUSR1 switches the Hub off, SIGUSR2 on again.
// The keys are the bundle's; nothing here is a test key.

#include "provisioning_test_support.hpp"

#include "obduck/bridge_rx/bridge_rx.hpp"
#include "obduck/crypto/crypto.hpp"
#include "obduck/link_loopback/link_loopback.hpp"
#include "obduck/product_stack/topic_plan.hpp"
#include "obduck/provisioning/buffered_digest.hpp"
#include "obduck/rt_publisher/rt_publisher.hpp"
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

#include <array>
#include <cerrno>
#include <chrono>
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
volatile sig_atomic_t hub_switched_off = 0;

void on_signal(int) {
    stop_requested = 1;
}

void on_hub_off(int) {
    hub_switched_off = 1;
}

void on_hub_on(int) {
    hub_switched_off = 0;
}

uint64_t steady_ms() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

uint32_t bridge_clock_ms() {
    return static_cast<uint32_t>(steady_ms());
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

    bool active = false;

    Device(Flash& source, uint32_t kind, const char* hardware,
           const usb_protocol::StatusSource* status_source)
        : flash(source) {
        staging.boot();
        store.recover();

        provisioning::DeviceIdentity identity;
        identity.role = kind;  // usb_protocol's device kinds are obduck_ctl_DeviceRole's values
        identity.hardware = hardware;

        usb_protocol::DeviceState state;
        state.kind = kind;
        state.hardware_revision.assign(hardware);
        state.firmware_version.assign("host-sim");
        const uint8_t mac[6] = {0x02, 0x3c, 0x71, 0x11, 0x22, 0x33};
        state.factory_wifi_mac.assign(mac, sizeof(mac));
        active = provisioning::load_active_configuration(store, dictionary, identity,
                                                         bundle_buffer.data(),
                                                         bundle_buffer.size(), *decoded, state);
        boot_state = state;

        activator.reset(new provisioning::UsbBundleActivator(store, dictionary, identity,
                                                             bundle_buffer.data(),
                                                             bundle_buffer.size(), *decoded));
        usb_protocol::DispatcherConfig config;
        config.origin = usb_protocol::TransportOrigin::LOCAL_USB;
        config.device = state;
        config.staging = &staging;
        config.digest = &digest;
        config.activator = activator.get();
        config.status_source = status_source;
        dispatcher.reset(new usb_protocol::Dispatcher(config));
    }

    usb_protocol::DeviceState boot_state;
};

// A provisioned Bridge and the Hub it hears, over link_loopback. The Hub is built from the
// Bridge's own bundle - its broadcast key, project and dictionary - because a Hub provisioned
// into the same project holds the same three. It stands in for the air, not for the Bridge:
// everything on the Bridge's side is the code fw_bridge runs.
class BridgeAir : public usb_protocol::StatusSource {
public:
    static constexpr std::size_t EVENT_PERIOD_FLOOR_MS = 20;

    bool start(const provisioning::Bundle& bundle, const rt_publisher::HoldSchedule& hold) {
        if (product_stack::topic_plan_from_dictionary(bundle.signal_dictionary.bytes,
                                                      bundle.signal_dictionary.size, plan_) !=
                product_stack::PlanStatus::OK ||
            dictionary_.parse(bundle.signal_dictionary.bytes, bundle.signal_dictionary.size) !=
                gauge_ui::ParseStatus::OK) {
            return false;
        }
        radio_session::SessionConfig hub_config;
        hub_config.own_address = rt_publisher::HUB_ADDRESS;
        std::memcpy(hub_config.project_id.data(), bundle.project_id.bytes, 16);
        hub_config.own_device_id.fill(0x4a);
        std::memcpy(hub_config.broadcast_key.data(), bundle.broadcast_key.bytes, 32);
        hub_.configure(hub_config);
        hub_sequencer_.begin_boot(hub_epochs_);

        radio_session::SessionConfig bridge_config = hub_config;
        bridge_config.own_address = bridge_rx::BRIDGE_ADDRESS;
        std::memcpy(bridge_config.own_device_id.data(), bundle.device_id.bytes, 16);
        bridge_.configure(bridge_config);
        bridge_.set_receiver(&receiver_);

        source_.attach(plan_);
        source_.set_hold(hold);
        rt_publisher::HubIdentity identity;
        identity.project_id = hub_config.project_id;
        identity.hub_device_id = hub_config.own_device_id;
        identity.project_revision = bundle.project_revision;
        crypto::Sha256Digest digest{};
        crypto::sha256(bundle.signal_dictionary.bytes, bundle.signal_dictionary.size, digest);
        std::memcpy(identity.dictionary_sha256.data(), digest.data(), 32);
        identity.espnow_channel = static_cast<uint8_t>(bundle.espnow_channel);
        identity.boot_nonce.fill(0x5b);
        hub_boot_ms_ = steady_ms();
        started_ = publisher_.start(identity, 0);
        return started_;
    }

    // One step of the air and of the Bridge's telemetry, at the real clock.
    void step(usb_protocol::Dispatcher& dispatcher) {
        if (!started_) {
            return;
        }
        const uint64_t now = steady_ms();
        if (hub_switched_off == 0) {
            publisher_.tick((now - hub_boot_ms_) * 1000u);
        }
        network_.pump();

        const uint32_t hz = dispatcher.granted_hz();
        if (!dispatcher.telemetry_subscribed() || hz == 0) {
            return;
        }
        uint64_t period = 1000u / hz;
        if (period < EVENT_PERIOD_FLOOR_MS) {
            period = EVENT_PERIOD_FLOOR_MS;
        }
        if (now - last_event_ms_ < period) {
            return;
        }
        last_event_ms_ = now;
        receiver_.build_event(static_cast<uint32_t>(now), event_);
        dispatcher.telemetry().publish(event_);
    }

    usb_protocol::LiveStatus live_status() const override {
        usb_protocol::LiveStatus live;
        live.streaming = started_ && receiver_.receiving(bridge_clock_ms());
        live.configuration_fault = receiver_.binding() == bridge_rx::Binding::DICTIONARY_MISMATCH;
        live.uptime_us = steady_ms() * 1000u;
        return live;
    }

private:
    class MemoryEpochs : public wire::EpochStore {
    public:
        wire::EpochLoad load_epoch(uint16_t& epoch_out) override {
            epoch_out = epoch_;
            return wire::EpochLoad::FOUND;
        }
        bool store_epoch(uint16_t epoch) override {
            epoch_ = epoch;
            return true;
        }

    private:
        uint16_t epoch_ = 0;
    };

    bool started_ = false;
    uint64_t hub_boot_ms_ = 0;
    uint64_t last_event_ms_ = 0;
    link_loopback::LoopbackNetwork network_;
    link_loopback::LoopbackLink hub_link_{network_, link::Address{{0x02, 0x4a, 0, 0, 0, 1}}};
    link_loopback::LoopbackLink bridge_link_{network_, link::Address{{0x02, 0x3c, 0x71, 0x11, 0x22, 0x33}}};
    MemoryEpochs hub_epochs_;
    wire::NonceSequencer hub_sequencer_;
    wire::NonceSequencer bridge_sequencer_;  // never started, as on the device
    radio_session::RadioSession hub_{hub_link_, hub_sequencer_};
    radio_session::RadioSession bridge_{bridge_link_, bridge_sequencer_};
    rt_publisher::TopicPlan plan_;
    rt_publisher::SimulatedTopic source_;
    rt_publisher::HubPublisher publisher_{hub_, source_};
    gauge_ui::SignalDictionary dictionary_;
    bridge_rx::BridgeReceiver receiver_{dictionary_, &bridge_clock_ms};
    usb_protocol::TelemetryEvent event_;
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
        std::fprintf(stderr, "usage: provision_device_sim --link <path> [--role gauge|hub|bridge] "
                             "[--cut-at-offset N] [--cut disconnect|reboot] "
                             "[--hold-group N --hold-period-ms N --hold-ms N]\n");
        return 2;
    }
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGUSR1, on_hub_off);
    signal(SIGUSR2, on_hub_on);

    const std::string role = flag_value(argc, argv, "--role", "gauge");
    const uint32_t kind = role == "hub"      ? usb_protocol::DEVICE_ROLE_HUB
                          : role == "bridge" ? usb_protocol::DEVICE_ROLE_BRIDGE
                                             : usb_protocol::DEVICE_ROLE_GAUGE;
    const char* default_hardware = role == "hub"      ? "obduck-hub-mvp"
                                   : role == "bridge" ? "obduck-bridge-mvp"
                                                      : GAUGE_HARDWARE;
    const std::string hardware = flag_value(argc, argv, "--hardware", default_hardware);

    rt_publisher::HoldSchedule hold;
    {
        const std::string group = flag_value(argc, argv, "--hold-group", nullptr);
        if (!group.empty()) {
            hold.enabled = true;
            hold.group = static_cast<uint8_t>(std::atoi(group.c_str()));
            hold.period_ms = static_cast<uint32_t>(
                std::atoi(flag_value(argc, argv, "--hold-period-ms", "20000").c_str()));
            hold.hold_ms =
                static_cast<uint32_t>(std::atoi(flag_value(argc, argv, "--hold-ms", "5000").c_str()));
        }
    }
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

        std::unique_ptr<BridgeAir> air(new BridgeAir());
        Device device(flash, kind, hardware.c_str(),
                      kind == usb_protocol::DEVICE_ROLE_BRIDGE ? air.get() : nullptr);
        if (kind == usb_protocol::DEVICE_ROLE_BRIDGE && device.active) {
            const bool hearing = air->start(*device.decoded, hold);
            std::printf("AIR %s\n", hearing ? "hub publishing" : "refused");
            std::fflush(stdout);
        }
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
            // The air and the telemetry run whether or not the Console wrote anything.
            air->step(*device.dispatcher);
            if (connected) {
                session.service();
            }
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
