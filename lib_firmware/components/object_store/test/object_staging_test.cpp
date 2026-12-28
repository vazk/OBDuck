// FlashObjectStagingStore: the object transfer's staging slot over NOR flash that loses power on
// command (D-094; docs/17 § Interruptions, "kept to the last durable byte").
//
// Two halves. The store alone: the record, the thermometer and the scrub, with a power cut at
// every byte programmed and every sector erased while opening, staging and clearing. Then a
// whole transaction through the real dispatcher over this store, cut at every point of its
// chunks, rebooted, resumed from what GetObjectTransferStatus reports, and committed: the
// activator must be handed exactly the object, never a blend.

#include "obduck/object_store/flash_object_staging_store.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/object_messages.hpp"

#include "object_store_test_support.hpp"

#include "obduck_test.hpp"

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace obduck::object_store;
using namespace obduck::object_store::test_support;
using namespace obduck::usb_protocol;

namespace {

constexpr std::size_t MAX_OBJECT = MAX_DISPLAY_BUNDLE_BYTES;
const char* const HARDWARE = "waveshare-amoled-143";

std::vector<uint8_t> pattern(std::size_t length, uint8_t seed = 0x31) {
    std::vector<uint8_t> bytes(length, 0);
    for (std::size_t index = 0; index < length; index = index + 1) {
        bytes[index] = static_cast<uint8_t>((index * 7 + seed) & 0xFF);
    }
    return bytes;
}

TransactionId transaction_id(uint8_t seed) {
    uint8_t bytes[16];
    for (std::size_t index = 0; index < 16; index = index + 1) {
        bytes[index] = static_cast<uint8_t>(seed + index);
    }
    TransactionId id;
    id.assign(bytes, sizeof(bytes));
    return id;
}

DeviceId gauge_id() {
    uint8_t bytes[16];
    for (std::size_t index = 0; index < 16; index = index + 1) {
        bytes[index] = static_cast<uint8_t>(0xC0 + index);
    }
    DeviceId id;
    id.assign(bytes, sizeof(bytes));
    return id;
}

ObjectManifest manifest_for(const std::vector<uint8_t>& bytes) {
    ObjectManifest manifest;
    manifest.sha256 = sha256_of(bytes);
    manifest.object_id.assign(manifest.sha256.data(), manifest.sha256.length());
    manifest.object_type = OBJECT_TYPE_DISPLAY_BUNDLE;
    manifest.target_device_id = gauge_id();
    manifest.target_hw.assign(HARDWARE);
    manifest.format_version = SUPPORTED_DISPLAY_BUNDLE_FORMAT;
    manifest.encoded_size = bytes.size();
    manifest.decoded_size_limit = bytes.size();
    return manifest;
}

// The longest manifest the bounds allow: what the record has to hold.
ObjectManifest widest_manifest() {
    ObjectManifest manifest = manifest_for(pattern(MAX_OBJECT));
    manifest.object_type = OBJECT_TYPE_ECU_PACKAGE;
    manifest.target_hw.assign("0123456789abcdef0123456789abcdef");
    manifest.format_version = 0xFFFFFFFFu;
    manifest.encoded_size = MAX_OBJECT;
    manifest.decoded_size_limit = 0xFFFFFFFFFFFFFFFFull;
    return manifest;
}

bool same_manifest(const ObjectManifest& left, const ObjectManifest& right) {
    return left.object_id.equals(right.object_id) && left.object_type == right.object_type &&
           left.target_device_id.equals(right.target_device_id) &&
           left.target_hw.length() == right.target_hw.length() &&
           std::memcmp(left.target_hw.data(), right.target_hw.data(), left.target_hw.length()) ==
               0 &&
           left.format_version == right.format_version &&
           left.encoded_size == right.encoded_size &&
           left.decoded_size_limit == right.decoded_size_limit && left.sha256.equals(right.sha256);
}

// A store over its own flash; reboot() rebuilds the store from that flash, as a power cycle.
struct StoreRig {
    PowerBudget power;
    SimFlash flash{staging_flash_bytes(MAX_OBJECT), power};
    std::unique_ptr<FlashObjectStagingStore> store;

    StoreRig() {
        reboot();
    }

    void reboot() {
        store.reset(new FlashObjectStagingStore(flash, MAX_OBJECT));
        store->boot();
    }

    bool stage(uint32_t offset, const std::vector<uint8_t>& bytes) {
        return store->write(offset, bytes.data(), bytes.size()) &&
               store->record_progress(offset + static_cast<uint32_t>(bytes.size()));
    }
};

std::vector<uint8_t> slice(const std::vector<uint8_t>& bytes, std::size_t from, std::size_t to) {
    return std::vector<uint8_t>(bytes.begin() + static_cast<std::ptrdiff_t>(from),
                                bytes.begin() + static_cast<std::ptrdiff_t>(to));
}

}  // namespace

// --- the store alone --------------------------------------------------------------------------

OBDUCK_TEST(blank_flash_holds_no_transaction_and_reports_the_object_limit_as_capacity) {
    StoreRig rig;
    StagedObjectTransaction recovered;
    OBDUCK_CHECK(!rig.store->recover_transaction(recovered));
    OBDUCK_CHECK_EQ(rig.store->capacity(), MAX_OBJECT);
    OBDUCK_CHECK(rig.flash.is_erased());
}

OBDUCK_TEST(capacity_never_exceeds_the_data_sectors_or_the_progress_bitmap) {
    PowerBudget power;
    SimFlash small(FLASH_SECTOR * (OBJECT_STAGING_METADATA_SECTORS + 1), power);
    OBDUCK_CHECK_EQ(FlashObjectStagingStore(small, MAX_OBJECT).capacity(), FLASH_SECTOR);
    SimFlash large(FLASH_SECTOR * 32, power);
    OBDUCK_CHECK_EQ(FlashObjectStagingStore(large, 1u << 20).capacity(),
                    (OBJECT_STAGING_METADATA_SECTORS * FLASH_SECTOR -
                     OBJECT_STAGING_PROGRESS_OFFSET) *
                        8);
    // The bitmap holds a maximal display bundle (D-100).
    OBDUCK_CHECK((OBJECT_STAGING_METADATA_SECTORS * FLASH_SECTOR - OBJECT_STAGING_PROGRESS_OFFSET) *
                     8 >=
                 MAX_OBJECT);
    SimFlash one(FLASH_SECTOR * OBJECT_STAGING_METADATA_SECTORS, power);
    OBDUCK_CHECK_EQ(FlashObjectStagingStore(one, MAX_OBJECT).capacity(), 0u);
    FlashObjectStagingStore none(one, MAX_OBJECT);
    OBDUCK_CHECK(!none.clear());
    OBDUCK_CHECK(!none.open_transaction(transaction_id(1), manifest_for(pattern(10))));
}

OBDUCK_TEST(an_open_transaction_its_manifest_and_its_progress_survive_a_reboot) {
    StoreRig rig;
    const std::vector<uint8_t> object = pattern(2567);
    const ObjectManifest manifest = manifest_for(object);
    OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x10), manifest));
    OBDUCK_CHECK(rig.stage(0, slice(object, 0, 1024)));
    OBDUCK_CHECK(rig.stage(1024, slice(object, 1024, 2048)));
    rig.reboot();

    StagedObjectTransaction recovered;
    OBDUCK_CHECK(rig.store->recover_transaction(recovered));
    OBDUCK_CHECK(recovered.transaction_id.equals(transaction_id(0x10)));
    OBDUCK_CHECK(same_manifest(recovered.manifest, manifest));
    OBDUCK_CHECK_EQ(recovered.next_offset, 2048u);
    std::vector<uint8_t> staged(2048);
    OBDUCK_CHECK(rig.store->read(0, staged.data(), staged.size()));
    OBDUCK_CHECK(staged == slice(object, 0, 2048));
}

OBDUCK_TEST(the_widest_manifest_the_bounds_allow_fits_the_record_and_comes_back_whole) {
    StoreRig rig;
    const ObjectManifest manifest = widest_manifest();
    uint8_t encoded[MAX_OBJECT_MANIFEST_ENCODED] = {};
    std::size_t length = 0;
    OBDUCK_CHECK(encode_object_manifest(manifest, encoded, sizeof(encoded), length));
    // nanopb's bound, 150, counts a uint64 size at ten bytes; a size the slot can hold takes
    // two. Every other field is at its widest here.
    OBDUCK_CHECK(length >= MAX_OBJECT_MANIFEST_ENCODED - 8 && length <= MAX_OBJECT_MANIFEST_ENCODED);
    OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x20), manifest));
    rig.reboot();
    StagedObjectTransaction recovered;
    OBDUCK_CHECK(rig.store->recover_transaction(recovered));
    OBDUCK_CHECK(same_manifest(recovered.manifest, manifest));
}

OBDUCK_TEST(open_refuses_what_the_record_or_the_slot_cannot_hold_without_touching_flash) {
    StoreRig rig;
    ObjectManifest too_large = manifest_for(pattern(10));
    too_large.encoded_size = MAX_OBJECT + 1;
    OBDUCK_CHECK(!rig.store->open_transaction(transaction_id(0x10), too_large));
    TransactionId short_id;
    const uint8_t bytes[15] = {1};
    short_id.assign(bytes, sizeof(bytes));
    OBDUCK_CHECK(!rig.store->open_transaction(short_id, manifest_for(pattern(10))));
    OBDUCK_CHECK(rig.flash.is_erased());
}

OBDUCK_TEST(a_chunk_ending_exactly_on_a_byte_boundary_of_the_bitmap_counts_exactly) {
    StoreRig rig;
    const std::vector<uint8_t> object = pattern(64);
    OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x30), manifest_for(object)));
    for (uint32_t end : {1u, 7u, 8u, 9u, 16u, 63u, 64u}) {
        OBDUCK_CHECK(rig.store->record_progress(end));
        StagedObjectTransaction recovered;
        OBDUCK_CHECK(rig.store->recover_transaction(recovered));
        OBDUCK_CHECK_EQ(recovered.next_offset, end);
    }
    OBDUCK_CHECK_EQ(rig.flash.illegal_programs, 0u);
}

OBDUCK_TEST(progress_after_a_reboot_continues_without_reprogramming_what_it_claimed) {
    StoreRig rig;
    const std::vector<uint8_t> object = pattern(3000);
    OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x40), manifest_for(object)));
    OBDUCK_CHECK(rig.stage(0, slice(object, 0, 1003)));
    rig.reboot();
    OBDUCK_CHECK(rig.stage(1003, slice(object, 1003, 2027)));
    OBDUCK_CHECK(rig.stage(2027, slice(object, 2027, 3000)));
    StagedObjectTransaction recovered;
    OBDUCK_CHECK(rig.store->recover_transaction(recovered));
    OBDUCK_CHECK_EQ(recovered.next_offset, 3000u);
    OBDUCK_CHECK_EQ(rig.flash.illegal_programs, 0u);
}

OBDUCK_TEST(a_flipped_bit_in_any_byte_of_the_record_invalidates_the_transaction) {
    for (std::size_t offset = 0; offset < OBJECT_STAGING_RECORD_BYTES; offset = offset + 1) {
        StoreRig rig;
        OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x50), manifest_for(pattern(500))));
        rig.flash.flip_bit(offset);
        StagedObjectTransaction recovered;
        OBDUCK_CHECK_EQ(std::string("record byte ") + std::to_string(offset) +
                            (rig.store->recover_transaction(recovered) ? " believed" : " refused"),
                        std::string("record byte ") + std::to_string(offset) + " refused");
    }
}

OBDUCK_TEST(a_hole_in_the_progress_bitmap_counts_only_the_prefix_before_it) {
    StoreRig rig;
    const std::vector<uint8_t> object = pattern(100);
    OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x60), manifest_for(object)));
    // Bits 0..19 and 24..39 cleared by hand, bits 20..23 left set: a torn program.
    rig.flash.poke(OBJECT_STAGING_PROGRESS_OFFSET + 0, 0x00);
    rig.flash.poke(OBJECT_STAGING_PROGRESS_OFFSET + 1, 0x00);
    rig.flash.poke(OBJECT_STAGING_PROGRESS_OFFSET + 2, 0xF0);
    rig.flash.poke(OBJECT_STAGING_PROGRESS_OFFSET + 3, 0x00);
    rig.flash.poke(OBJECT_STAGING_PROGRESS_OFFSET + 4, 0x00);
    StagedObjectTransaction recovered;
    OBDUCK_CHECK(rig.store->recover_transaction(recovered));
    OBDUCK_CHECK_EQ(recovered.next_offset, 20u);
}

OBDUCK_TEST(clear_removes_the_transaction_and_erases_every_data_byte) {
    StoreRig rig;
    const std::vector<uint8_t> object = pattern(5000);
    OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x70), manifest_for(object)));
    OBDUCK_CHECK(rig.stage(0, slice(object, 0, 1024)));
    OBDUCK_CHECK(rig.store->clear());
    StagedObjectTransaction recovered;
    OBDUCK_CHECK(!rig.store->recover_transaction(recovered));
    OBDUCK_CHECK(rig.flash.is_erased());
}

OBDUCK_TEST(boot_scrubs_debris_and_leaves_a_valid_pending_transaction_alone) {
    {
        StoreRig rig;
        rig.flash.poke(FLASH_SECTOR + 10, 0x12);   // bytes with no record
        rig.flash.poke(40, 0x00);                  // a record body with no digest
        rig.reboot();
        OBDUCK_CHECK(rig.flash.is_erased());
    }
    {
        StoreRig rig;
        const std::vector<uint8_t> object = pattern(700);
        OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x71), manifest_for(object)));
        OBDUCK_CHECK(rig.stage(0, object));
        const std::size_t erases = rig.flash.erases;
        rig.reboot();
        OBDUCK_CHECK_EQ(rig.flash.erases, erases);
        std::vector<uint8_t> staged(object.size());
        OBDUCK_CHECK(rig.store->read(0, staged.data(), staged.size()));
        OBDUCK_CHECK(staged == object);
    }
}

OBDUCK_TEST(storage_failures_and_out_of_range_access_surface_instead_of_claiming_success) {
    StoreRig rig;
    const std::vector<uint8_t> object = pattern(100);
    uint8_t byte = 0;
    OBDUCK_CHECK(!rig.store->write(MAX_OBJECT, object.data(), 1));
    OBDUCK_CHECK(!rig.store->read(MAX_OBJECT - 1, &byte, 2));
    OBDUCK_CHECK(!rig.store->record_progress(MAX_OBJECT + 1));
    OBDUCK_CHECK(rig.flash.is_erased());

    rig.flash.fail_program = true;
    OBDUCK_CHECK(!rig.store->open_transaction(transaction_id(0x72), manifest_for(object)));
    rig.flash.fail_program = false;
    OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x72), manifest_for(object)));
    rig.flash.fail_program = true;
    OBDUCK_CHECK(!rig.store->write(0, object.data(), object.size()));
    OBDUCK_CHECK(!rig.store->record_progress(10));
    rig.flash.fail_program = false;
    OBDUCK_CHECK(rig.stage(0, object));
    rig.flash.fail_erase = true;
    OBDUCK_CHECK(!rig.store->clear());
    rig.flash.fail_erase = false;
    rig.flash.fail_read = true;
    StagedObjectTransaction recovered;
    OBDUCK_CHECK(!rig.store->recover_transaction(recovered));
    rig.flash.fail_read = false;
}

OBDUCK_TEST(clearing_an_already_empty_slot_succeeds_without_erasing_anything) {
    StoreRig rig;
    rig.power.set_budget(0);
    OBDUCK_CHECK(rig.store->clear());
    OBDUCK_CHECK_EQ(rig.power.spent(), 0u);
}

OBDUCK_TEST(a_power_cut_at_every_point_of_opening_leaves_nothing_or_the_complete_record) {
    const ObjectManifest manifest = manifest_for(pattern(500, 0x44));
    std::size_t full_cost = 0;
    {
        StoreRig rig;
        OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x60), manifest_for(pattern(300))));
        OBDUCK_CHECK(rig.stage(0, pattern(300)));
        rig.power.set_budget(UNLIMITED);
        OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x50), manifest));
        full_cost = rig.power.spent();
    }
    OBDUCK_CHECK(full_cost > OBJECT_STAGING_RECORD_BYTES + 1);

    for (std::size_t budget = 0; budget <= full_cost; budget = budget + 1) {
        StoreRig rig;
        OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x60), manifest_for(pattern(300))));
        OBDUCK_CHECK(rig.stage(0, pattern(300)));

        rig.power.set_budget(budget);
        const bool opened = rig.store->open_transaction(transaction_id(0x50), manifest);
        rig.power.set_budget(UNLIMITED);
        rig.reboot();

        StagedObjectTransaction recovered;
        const bool found = rig.store->recover_transaction(recovered);
        if (found) {
            // A cut before the first erase leaves the old transaction whole; after it, only the
            // complete new record. Never a blend, and never the old one once its erase began.
            const bool is_new = recovered.transaction_id.equals(transaction_id(0x50));
            const bool is_old = recovered.transaction_id.equals(transaction_id(0x60));
            OBDUCK_CHECK(is_new || is_old);
            OBDUCK_CHECK(is_new || budget == 0);
            if (is_new) {
                OBDUCK_CHECK(same_manifest(recovered.manifest, manifest));
                OBDUCK_CHECK_EQ(recovered.next_offset, 0u);
            }
        } else {
            // Nothing pending is only right when the open did not report success.
            OBDUCK_CHECK_EQ(std::string("budget ") + std::to_string(budget) +
                                (opened ? " opened and lost" : " not opened"),
                            std::string("budget ") + std::to_string(budget) + " not opened");
            OBDUCK_CHECK(rig.flash.is_erased());
        }
    }
}

OBDUCK_TEST(a_power_cut_at_every_point_of_staging_leaves_a_true_prefix_and_resumes_exactly) {
    const std::vector<uint8_t> object = pattern(2567, 0x51);
    const ObjectManifest manifest = manifest_for(object);
    const auto stage_all = [&](StoreRig& rig) {
        return rig.store->open_transaction(transaction_id(0x70), manifest) &&
               rig.stage(0, slice(object, 0, 1024)) && rig.stage(1024, slice(object, 1024, 2048)) &&
               rig.stage(2048, slice(object, 2048, object.size()));
    };
    std::size_t full_cost = 0;
    {
        StoreRig rig;
        rig.power.set_budget(UNLIMITED);
        OBDUCK_CHECK(stage_all(rig));
        full_cost = rig.power.spent();
    }
    OBDUCK_CHECK(full_cost > object.size());

    std::size_t resumed = 0;
    for (std::size_t budget = 0; budget <= full_cost; budget = budget + 1) {
        StoreRig rig;
        rig.power.set_budget(budget);
        stage_all(rig);
        rig.power.set_budget(UNLIMITED);
        rig.reboot();

        StagedObjectTransaction recovered;
        if (!rig.store->recover_transaction(recovered)) {
            OBDUCK_CHECK(rig.flash.is_erased());
            continue;
        }
        resumed = resumed + 1;
        const uint32_t next = recovered.next_offset;
        OBDUCK_CHECK(next <= object.size());
        std::vector<uint8_t> staged(next);
        OBDUCK_CHECK(rig.store->read(0, staged.data(), staged.size()));
        OBDUCK_CHECK(next == 0 || std::memcmp(staged.data(), object.data(), next) == 0);

        // The Console resends everything from the reported offset; a torn chunk only completes.
        std::size_t offset = next;
        while (offset < object.size()) {
            const std::size_t end = std::min(object.size(), offset + 1024);
            OBDUCK_CHECK(rig.stage(static_cast<uint32_t>(offset), slice(object, offset, end)));
            offset = end;
        }
        std::vector<uint8_t> whole(object.size());
        OBDUCK_CHECK(rig.store->read(0, whole.data(), whole.size()));
        OBDUCK_CHECK(whole == object);
        OBDUCK_CHECK_EQ(rig.flash.illegal_programs, 0u);
    }
    OBDUCK_CHECK(resumed > object.size());
}

OBDUCK_TEST(a_power_cut_while_clearing_never_resurrects_the_transaction) {
    std::size_t full_cost = 0;
    {
        StoreRig rig;
        OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x71), manifest_for(pattern(5000))));
        OBDUCK_CHECK(rig.stage(0, pattern(5000)));
        rig.power.set_budget(UNLIMITED);
        OBDUCK_CHECK(rig.store->clear());
        full_cost = rig.power.spent();
    }
    OBDUCK_CHECK(full_cost > 1);
    for (std::size_t budget = 1; budget <= full_cost; budget = budget + 1) {
        StoreRig rig;
        OBDUCK_CHECK(rig.store->open_transaction(transaction_id(0x71), manifest_for(pattern(5000))));
        OBDUCK_CHECK(rig.stage(0, pattern(5000)));
        rig.power.set_budget(budget);
        rig.store->clear();
        rig.power.set_budget(UNLIMITED);
        rig.reboot();
        StagedObjectTransaction recovered;
        OBDUCK_CHECK(!rig.store->recover_transaction(recovered));
        OBDUCK_CHECK(rig.flash.is_erased());
    }
}

// --- a transaction through the dispatcher -----------------------------------------------------

namespace {

class OneTypeStatus : public ObjectStatusSource {
public:
    bool accepts(uint32_t object_type) const override {
        return object_type == OBJECT_TYPE_DISPLAY_BUNDLE;
    }
    void object_status(uint32_t object_type, ObjectStatus& out) const override {
        (void)object_type;
        out = ObjectStatus();
        out.supported_formats[0] = SUPPORTED_DISPLAY_BUNDLE_FORMAT;
        out.supported_format_count = 1;
        out.max_encoded_bytes = MAX_DISPLAY_BUNDLE_BYTES;
        out.has_display = true;
        out.display_profile = DISPLAY_PROFILE_WAVESHARE_143_CO5300;
    }
};

// Counts activations and keeps a copy of what it was handed.
class RecordingActivator : public ObjectActivator {
public:
    ObjectActivationResult activate(const ObjectStagingStore& staging, std::size_t length,
                                    const ObjectManifest& manifest) override {
        (void)manifest;
        calls = calls + 1;
        handed.assign(length, 0);
        staging.read(0, handed.data(), length);
        ObjectActivationResult result;
        result.activated = true;
        return result;
    }
    bool matches_active(const Sha256& sha256, uint64_t encoded_size) const override {
        (void)sha256;
        (void)encoded_size;
        return false;
    }
    int calls = 0;
    std::vector<uint8_t> handed;
};

struct Answer {
    uint32_t status = 0xFFFFFFFFu;
    std::vector<uint8_t> payload;
};

Answer exchange(Dispatcher& dispatcher, MessageType type, uint32_t request_id,
                const std::vector<uint8_t>& payload) {
    UsbHeader header;
    header.message_type = static_cast<uint16_t>(type);
    header.flags = FLAG_REQUEST;
    header.request_id = request_id;
    header.payload_length = static_cast<uint32_t>(payload.size());
    std::vector<uint8_t> wire(MAX_WIRE_RECORD_SIZE, 0);
    wire.resize(encode_record(header, payload.empty() ? nullptr : payload.data(), payload.size(),
                              wire.data(), wire.size()));
    RecordReceiver receiver;
    ReceiveOutcome request;
    for (const uint8_t byte : wire) {
        const ReceiveOutcome outcome = receiver.push(byte);
        if (outcome.status != ReceiveStatus::NEED_MORE) {
            request = outcome;
        }
    }
    PeerContext console;
    console.role = PeerRole::CONSOLE;
    const Dispatcher::Reply reply = dispatcher.handle(request, console);
    Answer answer;
    if (!reply.has_record) {
        return answer;
    }
    RecordReceiver reply_receiver;
    for (std::size_t index = 0; index < reply.record_length; index = index + 1) {
        const ReceiveOutcome outcome = reply_receiver.push(reply.record[index]);
        if (outcome.status == ReceiveStatus::RECORD) {
            answer.payload.assign(outcome.validation.payload,
                                  outcome.validation.payload + outcome.validation.payload_length);
        }
    }
    ResponseStatus preamble;
    if (decode_response_preamble(answer.payload.data(), answer.payload.size(), preamble)) {
        answer.status = preamble.status;
    }
    return answer;
}

template <typename Message, typename Encoder>
std::vector<uint8_t> encoded(const Message& message, Encoder encoder) {
    std::vector<uint8_t> buffer(MAX_OBJECT_REQUEST_ENCODED, 0);
    std::size_t length = 0;
    encoder(message, buffer.data(), buffer.size(), length);
    buffer.resize(length);
    return buffer;
}

// One boot of a Gauge over `flash`: the store booted from it, and a dispatcher over the store.
struct GaugeBoot {
    FlashObjectStagingStore staging;
    Sha256Staged digest;
    OneTypeStatus status;
    RecordingActivator& activator;
    std::unique_ptr<Dispatcher> dispatcher;
    uint32_t request_id = 1;

    GaugeBoot(SimFlash& flash, RecordingActivator& shared) : staging(flash, MAX_OBJECT), activator(shared) {
        staging.boot();
        DispatcherConfig config;
        config.device.kind = DEVICE_ROLE_GAUGE;
        config.device.hardware_revision.assign(HARDWARE);
        config.device.device_id = gauge_id();
        const uint8_t project[16] = {0xA0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
        config.device.project_id.assign(project, sizeof(project));
        config.digest = &digest;
        config.objects.staging = &staging;
        config.objects.activator = &activator;
        config.objects.status = &status;
        dispatcher.reset(new Dispatcher(config));
        HelloRequest hello;
        hello.console_protocol_major = PROTOCOL_MAJOR;
        uint8_t buffer[MAX_HELLO_REQUEST_ENCODED] = {};
        std::size_t length = 0;
        encode_hello_request(hello, buffer, sizeof(buffer), length);
        exchange(*dispatcher, MessageType::HELLO, next(), std::vector<uint8_t>(buffer, buffer + length));
    }

    uint32_t next() {
        request_id = request_id + 1;
        return request_id;
    }

    Answer begin(const TransactionId& id, const ObjectManifest& manifest) {
        BeginObjectTransferRequest request;
        request.transaction_id = id;
        request.has_manifest = true;
        request.manifest = manifest;
        return exchange(*dispatcher, MessageType::BEGIN_OBJECT_TRANSFER, next(),
                        encoded(request, encode_begin_object_transfer_request));
    }

    Answer chunk(const TransactionId& id, uint32_t offset, const std::vector<uint8_t>& object,
                 std::size_t length) {
        WriteObjectChunkRequest request;
        request.transaction_id = id;
        request.offset = offset;
        request.data.assign(object.data() + offset, length);
        return exchange(*dispatcher, MessageType::WRITE_OBJECT_CHUNK, next(),
                        encoded(request, encode_write_object_chunk_request));
    }

    GetObjectTransferStatusResponse transfer_status() {
        const Answer answer =
            exchange(*dispatcher, MessageType::GET_OBJECT_TRANSFER_STATUS, next(), {});
        GetObjectTransferStatusResponse response;
        decode_get_object_transfer_status_response(answer.payload.data(), answer.payload.size(),
                                                   response);
        return response;
    }

    Answer commit(const TransactionId& id, const ObjectManifest& manifest) {
        CommitObjectTransferRequest request;
        request.transaction_id = id;
        request.sha256 = manifest.sha256;
        request.encoded_size = manifest.encoded_size;
        return exchange(*dispatcher, MessageType::COMMIT_OBJECT_TRANSFER, next(),
                        encoded(request, encode_commit_object_transfer_request));
    }
};

}  // namespace

OBDUCK_TEST(a_transfer_cut_at_every_point_of_its_chunks_resumes_through_the_dispatcher_exactly) {
    const std::vector<uint8_t> object = pattern(2567, 0x5A);
    const ObjectManifest manifest = manifest_for(object);
    const TransactionId id = transaction_id(0x10);

    // Cost of Begin and every chunk, measured once, so the sweep covers every byte and erase.
    std::size_t full_cost = 0;
    {
        PowerBudget power;
        SimFlash flash(staging_flash_bytes(MAX_OBJECT), power);
        RecordingActivator activator;
        GaugeBoot boot(flash, activator);
        power.set_budget(UNLIMITED);
        boot.begin(id, manifest);
        for (std::size_t offset = 0; offset < object.size(); offset += 1024) {
            boot.chunk(id, static_cast<uint32_t>(offset), object,
                       std::min<std::size_t>(1024, object.size() - offset));
        }
        full_cost = power.spent();
    }
    OBDUCK_CHECK(full_cost > object.size());

    std::size_t resumed = 0;
    std::size_t restarted = 0;
    for (std::size_t budget = 0; budget <= full_cost; budget = budget + 7) {
        PowerBudget power;
        SimFlash flash(staging_flash_bytes(MAX_OBJECT), power);
        RecordingActivator activator;
        {
            GaugeBoot boot(flash, activator);
            power.set_budget(budget);
            boot.begin(id, manifest);
            for (std::size_t offset = 0; offset < object.size(); offset += 1024) {
                boot.chunk(id, static_cast<uint32_t>(offset), object,
                           std::min<std::size_t>(1024, object.size() - offset));
            }
        }
        power.set_budget(UNLIMITED);

        // The reboot, then what a Console does: ask, resume only on its own ID and hash.
        GaugeBoot boot(flash, activator);
        const GetObjectTransferStatusResponse status = boot.transfer_status();
        uint32_t offset = 0;
        if (status.transaction_active && status.transaction_id.equals(id) &&
            status.manifest_sha256.equals(manifest.sha256)) {
            resumed = resumed + 1;
            const Answer resume = boot.begin(id, manifest);
            BeginObjectTransferResponse begun;
            OBDUCK_CHECK(decode_begin_object_transfer_response(resume.payload.data(),
                                                               resume.payload.size(), begun));
            OBDUCK_CHECK(begun.resumed);
            OBDUCK_CHECK_EQ(begun.next_offset, status.next_offset);
            offset = status.next_offset;
        } else {
            OBDUCK_CHECK(!status.transaction_active);
            restarted = restarted + 1;
            OBDUCK_CHECK_EQ(boot.begin(id, manifest).status, 0u);
        }
        while (offset < object.size()) {
            const std::size_t length = std::min<std::size_t>(1024, object.size() - offset);
            OBDUCK_CHECK_EQ(boot.chunk(id, offset, object, length).status, 0u);
            offset = offset + static_cast<uint32_t>(length);
        }
        OBDUCK_CHECK_EQ(boot.commit(id, manifest).status, 0u);
        OBDUCK_CHECK_EQ(activator.calls, 1);
        OBDUCK_CHECK(activator.handed == object);
        OBDUCK_CHECK_EQ(flash.illegal_programs, 0u);
        StagedObjectTransaction left;
        OBDUCK_CHECK(!boot.staging.recover_transaction(left));
    }
    OBDUCK_CHECK(resumed > 0);
    OBDUCK_CHECK(restarted > 0);
}

OBDUCK_TEST(a_staged_byte_lost_in_flash_is_refused_at_commit_and_the_slot_is_erased) {
    PowerBudget power;
    SimFlash flash(staging_flash_bytes(MAX_OBJECT), power);
    RecordingActivator activator;
    const std::vector<uint8_t> object = pattern(2000, 0x33);
    const ObjectManifest manifest = manifest_for(object);
    const TransactionId id = transaction_id(0x20);
    {
        GaugeBoot boot(flash, activator);
        boot.begin(id, manifest);
        boot.chunk(id, 0, object, 1024);
        boot.chunk(id, 1024, object, 976);
    }
    flash.invert_byte(OBJECT_STAGING_METADATA_SECTORS * FLASH_SECTOR + 100);
    GaugeBoot boot(flash, activator);
    const Answer commit = boot.commit(id, manifest);
    OBDUCK_CHECK_EQ(commit.status, static_cast<uint32_t>(StatusCode::INTEGRITY_FAILED));
    OBDUCK_CHECK_EQ(activator.calls, 0);
    OBDUCK_CHECK(flash.is_erased());
}
