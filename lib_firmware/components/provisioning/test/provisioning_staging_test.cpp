// The flash staging slot, and the whole transaction stacked on top of it, under power loss.
//
// docs/17: staging "persists until commit, AbortProvision, or an explicitly confirmed
// BeginProvision that replaces a different pending transaction", and after a reboot
// GetProvisionStatus lets the Console resume. Invariant 14: an interrupted transfer leaves
// the previous object intact. The sweeps below cut power at every byte and every sector
// erase, first of the store alone and then of a complete transaction driven as USB records
// through the real dispatcher, activator, validator and configuration store.

#include "obduck/provisioning/staging_store.hpp"

#include "obduck/crypto/crypto.hpp"
#include "obduck/provisioning/usb_activator.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/messages.hpp"

#include "obduck_test.hpp"
#include "provisioning_test_support.hpp"

#include <cstring>
#include <memory>
#include <string>
#include <vector>

using obduck::provisioning::FlashStagingStore;
using obduck::provisioning::StagingFlash;
using obduck::provisioning::STAGING_PROGRESS_OFFSET;
using obduck::provisioning::STAGING_RECORD_BYTES;
using namespace obduck::provisioning::test_support;
using namespace obduck::usb_protocol;

namespace {

constexpr std::size_t SECTOR = 4096;
constexpr std::size_t STAGING_BYTES = 4 * SECTOR;   // metadata sector + three data sectors
constexpr std::size_t MAX_BUNDLE = 8883;            // schema/provisioning.options via nanopb

BundleManifest small_manifest(std::size_t size) {
    BundleManifest manifest;
    manifest.bundle_format_version = 1;
    const uint8_t device[16] = {0xA0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    manifest.target_device_id.assign(device, 16);
    manifest.target_hardware.assign("waveshare-amoled-143");
    const uint8_t project[16] = {0x10, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    manifest.project_id.assign(project, 16);
    manifest.project_revision = 7;
    manifest.encoded_size = size;
    manifest.decoded_size_limit = size + 32;
    uint8_t hash[32];
    for (std::size_t index = 0; index < 32; index = index + 1) {
        hash[index] = static_cast<uint8_t>(0xC0 + index);
    }
    manifest.sha256.assign(hash, 32);
    return manifest;
}

TransactionId transaction_id(uint8_t seed) {
    TransactionId id;
    uint8_t bytes[16];
    for (std::size_t index = 0; index < 16; index = index + 1) {
        bytes[index] = static_cast<uint8_t>(seed + index);
    }
    id.assign(bytes, 16);
    return id;
}

std::vector<uint8_t> pattern(std::size_t length, uint8_t seed = 0x31) {
    std::vector<uint8_t> out(length);
    for (std::size_t index = 0; index < length; index = index + 1) {
        out[index] = static_cast<uint8_t>(seed + index * 13);
    }
    return out;
}

bool same_manifest(const BundleManifest& left, const BundleManifest& right) {
    return left.bundle_format_version == right.bundle_format_version &&
           left.target_device_id.equals(right.target_device_id) &&
           left.target_hardware.length() == right.target_hardware.length() &&
           std::memcmp(left.target_hardware.data(), right.target_hardware.data(),
                       left.target_hardware.length()) == 0 &&
           left.project_id.equals(right.project_id) &&
           left.project_revision == right.project_revision &&
           left.encoded_size == right.encoded_size &&
           left.decoded_size_limit == right.decoded_size_limit &&
           left.sha256.equals(right.sha256);
}

struct StoreRig {
    PowerBudget power;
    SimFlash flash{STAGING_BYTES, power};
    std::unique_ptr<FlashStagingStore> store;

    StoreRig() {
        reboot();
    }

    void reboot() {
        store.reset(new FlashStagingStore(flash, MAX_BUNDLE));
        store->boot();
    }

    // Writes one chunk the way the dispatcher does: data first, then the claim.
    bool stage(uint32_t offset, const std::vector<uint8_t>& data) {
        return store->write(offset, data.data(), data.size()) &&
               store->record_progress(offset + static_cast<uint32_t>(data.size()));
    }
};

}  // namespace

OBDUCK_TEST(blank_flash_holds_no_transaction_and_reports_the_bundle_limit_as_capacity) {
    StoreRig rig;
    OBDUCK_CHECK_EQ(rig.store->capacity(), MAX_BUNDLE);
    StagedTransaction recovered;
    OBDUCK_CHECK(!rig.store->recover_transaction(recovered));
}

OBDUCK_TEST(capacity_never_exceeds_the_data_sectors_or_the_progress_bitmap) {
    PowerBudget power;
    SimFlash tiny(2 * SECTOR, power);  // one metadata sector, one data sector
    FlashStagingStore tiny_store(tiny, MAX_BUNDLE);
    OBDUCK_CHECK_EQ(tiny_store.capacity(), SECTOR);

    SimFlash huge(64 * SECTOR, power);
    FlashStagingStore huge_store(huge, 1u << 24);
    // Limited by the bits the metadata sector has room for, not by the sectors that exist.
    OBDUCK_CHECK_EQ(huge_store.capacity(), (SECTOR - STAGING_PROGRESS_OFFSET) * 8);
}

OBDUCK_TEST(an_open_transaction_and_its_progress_survive_a_reboot) {
    StoreRig rig;
    const BundleManifest manifest = small_manifest(2100);
    const std::vector<uint8_t> bundle = pattern(2100);
    OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x40), manifest));
    OBDUCK_CHECK(rig.stage(0, std::vector<uint8_t>(bundle.begin(), bundle.begin() + 1024)));
    OBDUCK_CHECK(rig.stage(1024, std::vector<uint8_t>(bundle.begin() + 1024, bundle.begin() + 1500)));

    rig.reboot();
    StagedTransaction recovered;
    OBDUCK_CHECK(rig.store->recover_transaction(recovered));
    OBDUCK_CHECK(recovered.transaction_id.equals(transaction_id(0x40)));
    OBDUCK_CHECK(same_manifest(recovered.manifest, manifest));
    OBDUCK_CHECK_EQ(recovered.next_offset, 1500u);

    std::vector<uint8_t> staged(1500);
    OBDUCK_CHECK(rig.store->read(0, staged.data(), staged.size()));
    OBDUCK_CHECK(std::memcmp(staged.data(), bundle.data(), staged.size()) == 0);
}

OBDUCK_TEST(a_chunk_ending_exactly_on_a_byte_boundary_of_the_bitmap_counts_exactly) {
    for (uint32_t length : {1u, 7u, 8u, 9u, 16u, 1024u, 1025u}) {
        StoreRig rig;
        OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x41), small_manifest(4096)));
        OBDUCK_CHECK(rig.stage(0, pattern(length)));
        StagedTransaction recovered;
        rig.reboot();
        OBDUCK_CHECK(rig.store->recover_transaction(recovered));
        OBDUCK_CHECK_EQ(recovered.next_offset, length);
    }
}

OBDUCK_TEST(progress_after_a_reboot_continues_without_reprogramming_what_it_claimed) {
    StoreRig rig;
    OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x4A), small_manifest(4096)));
    OBDUCK_CHECK(rig.stage(0, pattern(1024)));

    rig.reboot();
    const std::vector<uint8_t> more = pattern(1024);
    rig.power.set_budget(UNLIMITED);
    OBDUCK_CHECK(rig.store->write(1024, more.data(), more.size()));
    const std::size_t after_data = rig.power.spent();
    OBDUCK_CHECK(rig.store->record_progress(2048));
    const std::size_t progress_cost = rig.power.spent() - after_data;
    // 1024 more bits is 128 bytes of bitmap; re-claiming the first 128 would double it.
    OBDUCK_CHECK_EQ(progress_cost, std::size_t{128});

    StagedTransaction recovered;
    rig.reboot();
    OBDUCK_CHECK(rig.store->recover_transaction(recovered));
    OBDUCK_CHECK_EQ(recovered.next_offset, 2048u);
}

OBDUCK_TEST(a_flipped_bit_in_any_byte_of_the_record_invalidates_the_transaction) {
    for (std::size_t offset = 0; offset < STAGING_RECORD_BYTES; offset = offset + 1) {
        StoreRig rig;
        OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x42), small_manifest(100)));
        rig.reboot();
        StagedTransaction before;
        OBDUCK_CHECK(rig.store->recover_transaction(before));

        rig.flash.flip_bit(offset);
        rig.reboot();
        StagedTransaction after;
        OBDUCK_CHECK_EQ(std::string(rig.store->recover_transaction(after) ? "recovered" : "dropped") +
                            " after flipping record byte " + std::to_string(offset),
                        std::string("dropped after flipping record byte ") +
                            std::to_string(offset));
    }
}

OBDUCK_TEST(a_hole_in_the_progress_bitmap_counts_only_the_prefix_before_it) {
    StoreRig rig;
    OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x43), small_manifest(1000)));
    OBDUCK_CHECK(rig.stage(0, pattern(40)));
    // Bits 40..47 stay erased. A torn program of byte 6 cleared bit 49, then the cut.
    const uint8_t torn = static_cast<uint8_t>(~0x02u);
    OBDUCK_CHECK(rig.flash.program(STAGING_PROGRESS_OFFSET + 6, &torn, 1));

    rig.reboot();
    StagedTransaction recovered;
    OBDUCK_CHECK(rig.store->recover_transaction(recovered));
    OBDUCK_CHECK_EQ(recovered.next_offset, 40u);

    // A hole inside one byte: bits 41 and 43 cleared, bit 40 still set. Everything past the
    // first set bit is unproven, however many zeros follow it.
    const uint8_t spotty = static_cast<uint8_t>(~0x0Au);
    OBDUCK_CHECK(rig.flash.program(STAGING_PROGRESS_OFFSET + 5, &spotty, 1));
    rig.reboot();
    StagedTransaction spotted;
    OBDUCK_CHECK(rig.store->recover_transaction(spotted));
    OBDUCK_CHECK_EQ(spotted.next_offset, 40u);
}

OBDUCK_TEST(clear_removes_the_transaction_and_erases_every_data_byte) {
    StoreRig rig;
    OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x44), small_manifest(600)));
    OBDUCK_CHECK(rig.stage(0, pattern(600)));
    OBDUCK_CHECK(rig.store->clear());

    // Keys are staged in the clear: "deleted" means no staged byte remains anywhere.
    OBDUCK_CHECK(rig.flash.is_erased());
    rig.reboot();
    StagedTransaction recovered;
    OBDUCK_CHECK(!rig.store->recover_transaction(recovered));
}

OBDUCK_TEST(boot_scrubs_stale_data_left_by_a_cut_between_invalidating_and_erasing) {
    StoreRig rig;
    OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x45), small_manifest(600)));
    OBDUCK_CHECK(rig.stage(0, pattern(600)));

    // A clear whose power died after the record was erased: the record is gone, the bytes are
    // not. The stale bytes hold a bundle's keys, so boot erases them.
    rig.flash.erase_sector(0);
    rig.reboot();
    StagedTransaction recovered;
    OBDUCK_CHECK(!rig.store->recover_transaction(recovered));
    OBDUCK_CHECK(rig.flash.is_erased());
}

OBDUCK_TEST(boot_leaves_a_valid_pending_transaction_and_its_bytes_alone) {
    StoreRig rig;
    OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x46), small_manifest(600)));
    OBDUCK_CHECK(rig.stage(0, pattern(600)));
    rig.reboot();
    StagedTransaction recovered;
    OBDUCK_CHECK(rig.store->recover_transaction(recovered));
    OBDUCK_CHECK_EQ(recovered.next_offset, 600u);
}

OBDUCK_TEST(a_write_past_capacity_is_refused_without_touching_flash) {
    StoreRig rig;
    OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x47), small_manifest(100)));
    const std::vector<uint8_t> data = pattern(16);
    OBDUCK_CHECK(!rig.store->write(rig.store->capacity() - 8, data.data(), data.size()));
}

OBDUCK_TEST(storage_failures_surface_instead_of_claiming_success) {
    StoreRig rig;
    OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x48), small_manifest(100)));
    OBDUCK_CHECK(rig.stage(0, pattern(32)));

    rig.power.set_budget(0);
    OBDUCK_CHECK(!rig.store->open_transaction(transaction_id(0x49), small_manifest(100)));
    OBDUCK_CHECK(!rig.store->clear());
    const std::vector<uint8_t> chunk = pattern(16);
    OBDUCK_CHECK(!rig.store->write(100, chunk.data(), chunk.size()));
    OBDUCK_CHECK(!rig.store->record_progress(50));
}

OBDUCK_TEST(clearing_an_already_empty_slot_succeeds_without_erasing_anything) {
    StoreRig rig;
    rig.power.set_budget(0);
    OBDUCK_CHECK(rig.store->clear());
    OBDUCK_CHECK_EQ(rig.power.spent(), 0u);
}

OBDUCK_TEST(a_power_cut_at_every_point_of_opening_leaves_nothing_or_the_complete_record) {
    const BundleManifest manifest = small_manifest(500);
    // Measure the full cost, so the sweep below is not vacuous.
    // Measured against a slot that holds something, as every sweep case below does, so the
    // erases that opening performs are counted and the sweep covers them.
    std::size_t full_cost = 0;
    {
        StoreRig rig;
        OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x60), small_manifest(300)));
        OBDUCK_CHECK(rig.stage(0, pattern(300)));
        rig.power.set_budget(UNLIMITED);
        OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x50), manifest));
        full_cost = rig.power.spent();
    }
    OBDUCK_CHECK(full_cost > STAGING_RECORD_BYTES + 1);

    for (std::size_t budget = 0; budget <= full_cost; budget = budget + 1) {
        StoreRig rig;
        // A previous transaction, fully committed in the sense of its record and bytes.
        OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x60), small_manifest(300)));
        OBDUCK_CHECK(rig.stage(0, pattern(300)));

        rig.power.set_budget(budget);
        const bool opened = rig.store->open_transaction(transaction_id(0x50), manifest);
        rig.power.set_budget(UNLIMITED);
        rig.reboot();

        StagedTransaction recovered;
        const bool found = rig.store->recover_transaction(recovered);
        if (found) {
            // A cut before the first erase leaves the old transaction, whole; once the record
            // sector is erased it can only be the complete new record. Never a blend of the
            // two, and never the old one again after its erase began.
            const bool is_new = recovered.transaction_id.equals(transaction_id(0x50));
            const bool is_old = recovered.transaction_id.equals(transaction_id(0x60));
            OBDUCK_CHECK(is_new || is_old);
            OBDUCK_CHECK(is_new || budget == 0);
            if (is_new) {
                OBDUCK_CHECK(same_manifest(recovered.manifest, manifest));
                OBDUCK_CHECK_EQ(recovered.next_offset, 0u);
            }
        } else if (opened) {
            OBDUCK_CHECK_EQ(std::string("open reported success but no record at budget ") +
                                std::to_string(budget),
                            std::string(""));
        }
    }
}

OBDUCK_TEST(a_power_cut_at_every_point_of_staging_leaves_a_true_prefix_and_resumes_exactly) {
    const std::vector<uint8_t> bundle = pattern(2500, 0x51);
    std::size_t full_cost = 0;
    {
        StoreRig rig;
        rig.power.set_budget(UNLIMITED);
        OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x70), small_manifest(bundle.size())));
        OBDUCK_CHECK(rig.stage(0, std::vector<uint8_t>(bundle.begin(), bundle.begin() + 1024)));
        OBDUCK_CHECK(rig.stage(1024, std::vector<uint8_t>(bundle.begin() + 1024, bundle.begin() + 2048)));
        OBDUCK_CHECK(rig.stage(2048, std::vector<uint8_t>(bundle.begin() + 2048, bundle.end())));
        full_cost = rig.power.spent();
    }
    OBDUCK_CHECK(full_cost > bundle.size());

    bool saw_resume = false;
    for (std::size_t budget = 0; budget <= full_cost; budget = budget + 1) {
        StoreRig rig;
        rig.power.set_budget(budget);
        if (rig.store->open_transaction(transaction_id(0x70), small_manifest(bundle.size())) &&
            rig.stage(0, std::vector<uint8_t>(bundle.begin(), bundle.begin() + 1024)) &&
            rig.stage(1024, std::vector<uint8_t>(bundle.begin() + 1024, bundle.begin() + 2048))) {
            rig.stage(2048, std::vector<uint8_t>(bundle.begin() + 2048, bundle.end()));
        }
        rig.power.set_budget(UNLIMITED);
        rig.reboot();

        StagedTransaction recovered;
        if (!rig.store->recover_transaction(recovered)) {
            // Before the record's digest lands there is nothing pending, and nothing may be
            // reported as if there were.
            continue;
        }
        saw_resume = true;
        const uint32_t next = recovered.next_offset;
        OBDUCK_CHECK(next <= bundle.size());

        // What progress claims is true: those bytes are exactly the bundle's.
        std::vector<uint8_t> staged(next);
        OBDUCK_CHECK(rig.store->read(0, staged.data(), staged.size()));
        OBDUCK_CHECK(next == 0 || std::memcmp(staged.data(), bundle.data(), next) == 0);

        // Resume: the Console sends everything from the reported offset. Re-sending a torn
        // chunk must only ever complete it.
        std::size_t offset = next;
        while (offset < bundle.size()) {
            const std::size_t block = bundle.size() - offset < 1024 ? bundle.size() - offset : 1024;
            OBDUCK_CHECK(rig.stage(static_cast<uint32_t>(offset),
                                   std::vector<uint8_t>(bundle.begin() + offset,
                                                        bundle.begin() + offset + block)));
            offset = offset + block;
        }
        std::vector<uint8_t> whole(bundle.size());
        OBDUCK_CHECK(rig.store->read(0, whole.data(), whole.size()));
        OBDUCK_CHECK(whole == bundle);
        OBDUCK_CHECK_EQ(rig.flash.illegal_programs, 0u);
    }
    OBDUCK_CHECK(saw_resume);
}

OBDUCK_TEST(a_power_cut_while_clearing_never_resurrects_the_transaction) {
    std::size_t full_cost = 0;
    {
        StoreRig rig;
        OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x71), small_manifest(600)));
        OBDUCK_CHECK(rig.stage(0, pattern(600)));
        rig.power.set_budget(UNLIMITED);
        OBDUCK_CHECK(rig.store->clear());
        full_cost = rig.power.spent();
    }
    OBDUCK_CHECK(full_cost > 0);
    for (std::size_t budget = 1; budget <= full_cost; budget = budget + 1) {
        StoreRig rig;
        OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x71), small_manifest(600)));
        OBDUCK_CHECK(rig.stage(0, pattern(600)));
        rig.power.set_budget(budget);
        rig.store->clear();
        rig.power.set_budget(UNLIMITED);
        rig.reboot();
        StagedTransaction recovered;
        OBDUCK_CHECK(!rig.store->recover_transaction(recovered));
        // And the scrub at boot finished what the cut interrupted.
        OBDUCK_CHECK(rig.flash.is_erased());
    }
}

// --- the transaction end to end, on the flash store ----------------------------------------

namespace {

// A device over media that survives reboot: staging flash, slot flash, and everything a boot
// reconstructs from them.
struct Media {
    PowerBudget power;
    SimFlash staging_flash{STAGING_BYTES, power};
    SimFlash slot_flash{2 * SLOT_BYTES, power};

    Media() = default;
    // Starts a new device from another's flash, power restored.
    explicit Media(const Media& other) : power() {
        staging_flash.copy_from(other.staging_flash);
        slot_flash.copy_from(other.slot_flash);
    }
    Media& operator=(const Media&) = delete;
};

struct Booted {
    Media& media;
    SimSlots slots{media.slot_flash};
    std::vector<uint8_t> store_work = std::vector<uint8_t>(SLOT_BYTES, 0);
    std::vector<uint8_t> bundle_buffer = std::vector<uint8_t>(MAX_BUNDLE + 16, 0);
    std::unique_ptr<obduck::provisioning::Bundle> decoded{new obduck::provisioning::Bundle()};
    GaugeDictionaryCheck dictionary;
    FlashStagingStore staging{media.staging_flash, MAX_BUNDLE};
    obduck::provisioning::ConfigStore store{slots, store_work.data(), store_work.size()};
    std::unique_ptr<obduck::provisioning::UsbBundleActivator> activator;
    Sha256Staged digest;
    std::unique_ptr<Dispatcher> dispatcher;

    explicit Booted(Media& source) : media(source) {
        staging.boot();
        store.recover();
        activator.reset(new obduck::provisioning::UsbBundleActivator(
            store, dictionary, gauge_identity(), bundle_buffer.data(), bundle_buffer.size(),
            *decoded));
        DispatcherConfig config;
        config.origin = TransportOrigin::LOCAL_USB;
        config.device.kind = DEVICE_ROLE_GAUGE;
        config.device.hardware_revision.assign(GAUGE_HARDWARE);
        const uint8_t mac[6] = {0x02, 0xDF, 0xA1, 0x01, 0x02, 0x03};
        config.device.factory_wifi_mac.assign(mac, sizeof(mac));
        config.staging = &staging;
        config.digest = &digest;
        config.activator = activator.get();
        dispatcher.reset(new Dispatcher(config));
    }

    std::vector<uint8_t> active() const {
        std::vector<uint8_t> out(store.active_length());
        if (!store.read_active(out.data(), out.size())) {
            out.clear();
        }
        return out;
    }
};

uint32_t next_request_id() {
    static uint32_t counter = 0x10000;
    counter = counter + 1;
    return counter;
}

// One request to one dispatcher. A record that cannot be built is a test defect.
Exchange ask(Dispatcher& dispatcher, MessageType type, const std::vector<uint8_t>& payload) {
    return exchange_record(dispatcher, type, next_request_id(), payload);
}

std::vector<uint8_t> hello_payload() {
    HelloRequest hello;
    hello.console_protocol_major = PROTOCOL_MAJOR;
    hello.console_version.assign("0.1.0");
    std::vector<uint8_t> out(MAX_HELLO_REQUEST_ENCODED, 0);
    std::size_t length = 0;
    encode_hello_request(hello, out.data(), out.size(), length);
    out.resize(length);
    return out;
}

std::vector<uint8_t> begin_payload(const TransactionId& id, const BundleManifest& manifest,
                                   bool replace = false) {
    BeginProvisionRequest begin;
    begin.transaction_id = id;
    begin.has_manifest = true;
    begin.manifest = manifest;
    begin.replace_pending = replace;
    std::vector<uint8_t> out(MAX_PROVISION_REQUEST_ENCODED, 0);
    std::size_t length = 0;
    encode_begin_provision_request(begin, out.data(), out.size(), length);
    out.resize(length);
    return out;
}

std::vector<uint8_t> chunk_payload(const TransactionId& id, uint32_t offset, const uint8_t* data,
                                   std::size_t size) {
    WriteProvisionChunkRequest chunk;
    chunk.transaction_id = id;
    chunk.offset = offset;
    chunk.data.assign(data, size);
    std::vector<uint8_t> out(MAX_PROVISION_REQUEST_ENCODED, 0);
    std::size_t length = 0;
    encode_write_provision_chunk_request(chunk, out.data(), out.size(), length);
    out.resize(length);
    return out;
}

std::vector<uint8_t> status_payload(const TransactionId& id) {
    GetProvisionStatusRequest request;
    request.transaction_id = id;
    std::vector<uint8_t> out(MAX_PROVISION_REQUEST_ENCODED, 0);
    std::size_t length = 0;
    encode_get_provision_status_request(request, out.data(), out.size(), length);
    out.resize(length);
    return out;
}

std::vector<uint8_t> commit_payload(const TransactionId& id, const BundleManifest& manifest) {
    CommitProvisionRequest commit;
    commit.transaction_id = id;
    commit.sha256 = manifest.sha256;
    commit.encoded_size = manifest.encoded_size;
    std::vector<uint8_t> out(MAX_PROVISION_REQUEST_ENCODED, 0);
    std::size_t length = 0;
    encode_commit_provision_request(commit, out.data(), out.size(), length);
    out.resize(length);
    return out;
}

std::vector<uint8_t> abort_payload(const TransactionId& id) {
    AbortProvisionRequest abort;
    abort.transaction_id = id;
    std::vector<uint8_t> out(MAX_PROVISION_REQUEST_ENCODED, 0);
    std::size_t length = 0;
    encode_abort_provision_request(abort, out.data(), out.size(), length);
    out.resize(length);
    return out;
}

// Sends every chunk from `offset`, stopping at the first refused or unanswered one, which is
// what a power cut looks like from here.
bool send_chunks(Dispatcher& dispatcher, const TransactionId& id,
                 const std::vector<uint8_t>& bundle, std::size_t offset) {
    while (offset < bundle.size()) {
        const std::size_t block = bundle.size() - offset < 1024 ? bundle.size() - offset : 1024;
        const Exchange reply = ask(dispatcher, MessageType::WRITE_PROVISION_CHUNK,
                                   chunk_payload(id, static_cast<uint32_t>(offset),
                                                 bundle.data() + offset, block));
        if (!reply.ok()) {
            return false;
        }
        offset = offset + block;
    }
    return true;
}

struct FullTransaction {
    const std::vector<uint8_t>& bundle;
    BundleManifest manifest;
    TransactionId id;
};

// The whole Console side of a clean transaction. Returns the commit's answer.
Exchange run_session(Dispatcher& dispatcher, const FullTransaction& tx, bool replace = false) {
    if (!ask(dispatcher, MessageType::HELLO, hello_payload()).ok()) {
        return Exchange();
    }
    const Exchange began = ask(dispatcher, MessageType::BEGIN_PROVISION,
                               begin_payload(tx.id, tx.manifest, replace));
    if (!began.ok()) {
        return began;
    }
    if (!send_chunks(dispatcher, tx.id, tx.bundle, 0)) {
        return Exchange();
    }
    return ask(dispatcher, MessageType::COMMIT_PROVISION, commit_payload(tx.id, tx.manifest));
}

}  // namespace

OBDUCK_TEST(a_transaction_survives_a_reboot_and_the_status_names_it) {
    Media media;
    const std::vector<uint8_t> bundle = gauge_bundle(6, 2);
    BundleManifest manifest = gauge_manifest(bundle, 2);
    const TransactionId id = make_transaction_id(0xA1);
    {
        Booted booted(media);
        OBDUCK_CHECK(ask(*booted.dispatcher, MessageType::HELLO, hello_payload()).ok());
        OBDUCK_CHECK(ask(*booted.dispatcher, MessageType::BEGIN_PROVISION,
                         begin_payload(id, manifest)).ok());
        OBDUCK_CHECK(ask(*booted.dispatcher, MessageType::WRITE_PROVISION_CHUNK,
                         chunk_payload(id, 0, bundle.data(), 1024)).ok());
    }

    // Reboot: the transaction is still pending, in Hello and in GetProvisionStatus.
    Booted rebooted(media);
    const Exchange hello = ask(*rebooted.dispatcher, MessageType::HELLO, hello_payload());
    OBDUCK_CHECK(hello.ok());
    HelloResponse decoded_hello;
    OBDUCK_CHECK(decode_hello_response(hello.payload.data(), hello.payload.size(), decoded_hello));
    OBDUCK_CHECK_EQ(decoded_hello.provisioning_state,
                    static_cast<uint32_t>(PROVISIONING_STATE_PENDING_TRANSACTION));
    OBDUCK_CHECK(decoded_hello.pending_transaction_id.equals(id));

    const Exchange status = ask(*rebooted.dispatcher, MessageType::GET_PROVISION_STATUS,
                                status_payload(id));
    OBDUCK_CHECK(status.ok());
    GetProvisionStatusResponse decoded_status;
    OBDUCK_CHECK(decode_get_provision_status_response(status.payload.data(), status.payload.size(),
                                                      decoded_status));
    OBDUCK_CHECK(decoded_status.transaction_active);
    OBDUCK_CHECK(decoded_status.transaction_id.equals(id));
    OBDUCK_CHECK(decoded_status.manifest_sha256.equals(manifest.sha256));
    OBDUCK_CHECK_EQ(decoded_status.next_offset, 1024u);
    OBDUCK_CHECK_EQ(decoded_status.declared_size, static_cast<uint64_t>(bundle.size()));

    // BeginProvision with the same identity resumes it where the status said.
    const Exchange resumed = ask(*rebooted.dispatcher, MessageType::BEGIN_PROVISION,
                                 begin_payload(id, manifest));
    BeginProvisionResponse decoded_resumed;
    OBDUCK_CHECK(decode_begin_provision_response(resumed.payload.data(), resumed.payload.size(),
                                                 decoded_resumed));
    OBDUCK_CHECK(decoded_resumed.resumed);
    OBDUCK_CHECK_EQ(decoded_resumed.next_offset, 1024u);
    OBDUCK_CHECK(send_chunks(*rebooted.dispatcher, id, bundle, 1024));
    OBDUCK_CHECK(ask(*rebooted.dispatcher, MessageType::COMMIT_PROVISION,
                     commit_payload(id, manifest)).ok());
    OBDUCK_CHECK(rebooted.active() == bundle);
}

OBDUCK_TEST(a_committed_transaction_leaves_no_staged_secret_and_a_clean_hello) {
    Media media;
    const std::vector<uint8_t> bundle = gauge_bundle(6, 2);
    const FullTransaction tx{bundle, gauge_manifest(bundle, 2), make_transaction_id(0xA2)};
    {
        Booted booted(media);
        OBDUCK_CHECK(run_session(*booted.dispatcher, tx).ok());
    }
    OBDUCK_CHECK(media.staging_flash.is_erased());
    Booted rebooted(media);
    const Exchange hello = ask(*rebooted.dispatcher, MessageType::HELLO, hello_payload());
    HelloResponse decoded;
    OBDUCK_CHECK(decode_hello_response(hello.payload.data(), hello.payload.size(), decoded));
    OBDUCK_CHECK_EQ(decoded.provisioning_state,
                    static_cast<uint32_t>(PROVISIONING_STATE_FACTORY));
    OBDUCK_CHECK(decoded.pending_transaction_id.empty());
}

OBDUCK_TEST(abort_deletes_the_staged_bytes_and_nothing_comes_back_after_a_reboot) {
    Media media;
    const std::vector<uint8_t> bundle = gauge_bundle(6, 2);
    const BundleManifest manifest = gauge_manifest(bundle, 2);
    const TransactionId id = make_transaction_id(0xA3);
    {
        Booted booted(media);
        OBDUCK_CHECK(ask(*booted.dispatcher, MessageType::HELLO, hello_payload()).ok());
        OBDUCK_CHECK(ask(*booted.dispatcher, MessageType::BEGIN_PROVISION,
                         begin_payload(id, manifest)).ok());
        OBDUCK_CHECK(ask(*booted.dispatcher, MessageType::WRITE_PROVISION_CHUNK,
                         chunk_payload(id, 0, bundle.data(), 1024)).ok());
        OBDUCK_CHECK(ask(*booted.dispatcher, MessageType::ABORT_PROVISION, abort_payload(id)).ok());
    }
    OBDUCK_CHECK(media.staging_flash.is_erased());
    Booted rebooted(media);
    const Exchange status = ask(*rebooted.dispatcher, MessageType::GET_PROVISION_STATUS,
                                status_payload(id));
    GetProvisionStatusResponse decoded;
    OBDUCK_CHECK(decode_get_provision_status_response(status.payload.data(), status.payload.size(),
                                                      decoded));
    OBDUCK_CHECK(!decoded.transaction_active);
}

OBDUCK_TEST(a_confirmed_replace_removes_the_old_transaction_and_a_different_one_is_refused_without_it) {
    Media media;
    const std::vector<uint8_t> first = gauge_bundle(6, 2);
    const std::vector<uint8_t> second = gauge_bundle(9, 3);
    const BundleManifest first_manifest = gauge_manifest(first, 2);
    const BundleManifest second_manifest = gauge_manifest(second, 3);
    Booted booted(media);
    OBDUCK_CHECK(ask(*booted.dispatcher, MessageType::HELLO, hello_payload()).ok());
    OBDUCK_CHECK(ask(*booted.dispatcher, MessageType::BEGIN_PROVISION,
                     begin_payload(make_transaction_id(0xB1), first_manifest)).ok());

    const Exchange refused = ask(*booted.dispatcher, MessageType::BEGIN_PROVISION,
                                 begin_payload(make_transaction_id(0xB2), second_manifest));
    OBDUCK_CHECK_EQ(refused.status, static_cast<uint32_t>(StatusCode::BUSY));

    OBDUCK_CHECK(ask(*booted.dispatcher, MessageType::BEGIN_PROVISION,
                     begin_payload(make_transaction_id(0xB2), second_manifest, true)).ok());
    Booted rebooted(media);
    StagedTransaction recovered;
    OBDUCK_CHECK(rebooted.staging.recover_transaction(recovered));
    OBDUCK_CHECK(recovered.transaction_id.equals(make_transaction_id(0xB2)));
}

OBDUCK_TEST(a_torn_store_at_every_point_of_a_transaction_resumes_to_exactly_the_new_configuration) {
    // The property docs/17 and invariant 14 demand of the whole path. Provision OLD, then cut
    // power at every byte and every erase of a complete replacing transaction - manifest
    // persist, every chunk, the progress bits, the digest, the active slot, the staging clear.
    // After each cut the device reboots and the Console does what the protocol says: Hello,
    // GetProvisionStatus, and it either resumes the transaction it finds or starts one. The
    // end state must be exactly NEW, every time, and the active configuration seen at every
    // reboot before that must be exactly OLD or exactly NEW.
    const std::vector<uint8_t> old_bundle = gauge_bundle(6, 2);
    const std::vector<uint8_t> new_bundle = gauge_bundle(9, 3);
    const BundleManifest old_manifest = gauge_manifest(old_bundle, 2);
    const BundleManifest new_manifest = gauge_manifest(new_bundle, 3);
    const TransactionId tx_id = make_transaction_id(0xC1);

    // Provisioning OLD once and copying its flash keeps a sweep of thousands of cuts cheap.
    Media provisioned_old;
    {
        Booted booted(provisioned_old);
        const FullTransaction old_tx{old_bundle, old_manifest, make_transaction_id(0xC0)};
        OBDUCK_CHECK(run_session(*booted.dispatcher, old_tx).ok());
    }

    std::size_t full_cost = 0;
    {
        Media media(provisioned_old);
        media.power.set_budget(UNLIMITED);
        Booted booted(media);
        const FullTransaction tx{new_bundle, new_manifest, tx_id};
        OBDUCK_CHECK(run_session(*booted.dispatcher, tx).ok());
        full_cost = media.power.spent();
    }
    OBDUCK_CHECK(full_cost > new_bundle.size());

    // Every unit at the edges - the record and its digest, the last chunk, the active slot,
    // the staging clear - and every third unit across the chunk bodies in between, where the
    // store-level sweep above has already cut at every byte. A full-resolution run takes 15
    // seconds in a Debug build and finds nothing the stride does not.
    constexpr std::size_t EDGE_UNITS = 450;
    constexpr std::size_t BODY_STRIDE = 3;

    std::size_t resumed = 0;
    std::size_t restarted = 0;
    std::size_t already_new = 0;
    for (std::size_t budget = 0; budget <= full_cost;
         budget = (budget < EDGE_UNITS || budget + EDGE_UNITS >= full_cost) ? budget + 1
                                                                            : budget + BODY_STRIDE) {
        Media media(provisioned_old);

        media.power.set_budget(budget);
        {
            Booted booted(media);
            const FullTransaction tx{new_bundle, new_manifest, tx_id};
            run_session(*booted.dispatcher, tx);
        }
        media.power.set_budget(UNLIMITED);

        Booted rebooted(media);
        // Before the Console has done anything the store holds one configuration, whole.
        const bool old_active = rebooted.store.active_revision() == 2 &&
                                rebooted.active() == old_bundle;
        const bool new_active = rebooted.store.active_revision() == 3 &&
                                rebooted.active() == new_bundle;
        OBDUCK_CHECK_EQ(std::string((old_active || new_active) ? "whole" : "mixed") +
                            " at budget " + std::to_string(budget),
                        std::string("whole at budget ") + std::to_string(budget));

        OBDUCK_CHECK(ask(*rebooted.dispatcher, MessageType::HELLO, hello_payload()).ok());
        const Exchange status = ask(*rebooted.dispatcher, MessageType::GET_PROVISION_STATUS,
                                    status_payload(tx_id));
        GetProvisionStatusResponse decoded;
        OBDUCK_CHECK(decode_get_provision_status_response(status.payload.data(),
                                                          status.payload.size(), decoded));

        if (decoded.transaction_active) {
            OBDUCK_CHECK(decoded.transaction_id.equals(tx_id));
            OBDUCK_CHECK(decoded.manifest_sha256.equals(new_manifest.sha256));
            OBDUCK_CHECK(static_cast<uint64_t>(decoded.next_offset) <=
                         static_cast<uint64_t>(new_bundle.size()));
            const Exchange began = ask(*rebooted.dispatcher, MessageType::BEGIN_PROVISION,
                                       begin_payload(tx_id, new_manifest));
            OBDUCK_CHECK(began.ok());
            OBDUCK_CHECK(send_chunks(*rebooted.dispatcher, tx_id, new_bundle, decoded.next_offset));
            const Exchange committed = ask(*rebooted.dispatcher, MessageType::COMMIT_PROVISION,
                                           commit_payload(tx_id, new_manifest));
            OBDUCK_CHECK_EQ(std::string(committed.ok() ? "ok" : "refused") + " at budget " +
                                std::to_string(budget),
                            std::string("ok at budget ") + std::to_string(budget));
            resumed = resumed + 1;
        } else if (new_active) {
            already_new = already_new + 1;
        } else {
            const FullTransaction tx{new_bundle, new_manifest, make_transaction_id(0xC2)};
            OBDUCK_CHECK(run_session(*rebooted.dispatcher, tx).ok());
            restarted = restarted + 1;
        }
        OBDUCK_CHECK_EQ(rebooted.store.active_revision(), 3u);
        OBDUCK_CHECK(rebooted.active() == new_bundle);
        OBDUCK_CHECK_EQ(media.staging_flash.illegal_programs + media.slot_flash.illegal_programs, 0u);
    }
    // Every outcome actually occurred; a vacuous sweep would pass with any of these at zero.
    OBDUCK_CHECK(resumed > 0);
    OBDUCK_CHECK(restarted > 0);
    OBDUCK_CHECK(already_new > 0);
}
