// Checks that every setting survives saving to .atd (XML) and loading again.
//
// Per seed and radio model: fill an in-memory radio image with random printable bytes, read it
// into the Memory (like a read from the radio), encode it back into image A (what would be
// written to the radio), save the Memory to XML, re-initialise the Memory, load the XML and
// encode again into image B. A and B must be identical: every difference is a value that
// the .atd file loses (attribute name typo on load, a field that is saved but never read, ...).
//
// `xml-roundtrip-test checks` runs a fast set of deterministic checks instead (see below).
//
// Usage: xml-roundtrip-test [seeds] | checks | file.atd      Build: -DANYTONE_BUILD_TESTS=ON, target xml-roundtrip-test
#include <QCoreApplication>
#include <QBuffer>
#include <QFile>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <QDebug>
#include <cstring>
#include <map>
#include <random>
#include "device.h"

using namespace Anytone;

class MemDevice : public Device {
public:
    QByteArray image = QByteArray(0x8000000, char(0xff));
    QByteArray readMemoryAddress(int a, int l) override { return image.mid(a, l); }
    void writeMemoryAddress(int a, QByteArray d) override { image.replace(a, d.size(), d); }
    std::vector<QString> readDeviceInfo() override { return {QString("ID878UV2"), QString("V101")}; }
};

static QByteArray saveAtd(){
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    QXmlStreamWriter w(&buf);
    w.setAutoFormatting(true);
    Memory::saveData(w);
    return out;
}

// ---- Deterministic checks: xml-roundtrip-test checks ------------------------------------------
// Single fields at known offsets and the attribute names of .atd files. The random images above
// cannot find these: they compare what the encoder wrote with what the encoder writes again, and
// 0xffffffff or a bit that the decoder and the encoder place differently are rare in random data.
static int checks_run = 0;
static int checks_failed = 0;

static void check(bool ok, const QString &what, const QString &detail = QString()){
    checks_run++;
    if(ok) return;
    checks_failed++;
    qCritical().noquote() << "FAIL:" << what << detail;
}

static void checkInt(qint64 got, qint64 want, const QString &what){
    check(got == want, what, QString("got 0x%1, want 0x%2").arg(got, 0, 16).arg(want, 0, 16));
}

static void checkBytes(const QByteArray &got, const QByteArray &want, const QString &what){
    check(got == want, what, QString("got %1, want %2").arg(QString::fromLatin1(got.toHex(' ')), QString::fromLatin1(want.toHex(' '))));
}

static int byteAt(const QByteArray &data, int offset){
    return static_cast<uint8_t>(data.at(offset));
}

static void freshMemory(RadioModel model){
    Memory::radio_model = model;
    Memory::init();
}

static void loadDocument(const QByteArray &document){
    QXmlStreamReader xml(document);
    Memory::loadData(xml);
}

// Channel record byte 0x21: bit 0 time slot (0 = slot 1), bit 1 SMS confirmation, bits 2-3 DMR mode,
// bit 4 slot suit, bit 5 APRS RX, bit 7 work alone. Byte 0x34 bit 1 is the through mode (qdmr
// AnytoneCodeplug::ChannelElement and D868UVCodeplug::ChannelElement).
static void checkChannelBits(RadioModel model, const QString &radio){
    Memory::radio_model = model;
    auto encoded = [](void (*set)(Channel &)){
        Channel c;
        c.rx_frequency = 43800000;
        c.channel_type = 1;
        set(c);
        return c.encodeData();
    };
    checkInt(byteAt(encoded([](Channel &c){ c.time_slot = 1; }), 0x21), 0x01, radio + ": time slot 2 is 0x21 bit 0");
    checkInt(byteAt(encoded([](Channel &c){ c.sms_confirmation = true; }), 0x21), 0x02, radio + ": SMS confirmation is 0x21 bit 1");
    checkInt(byteAt(encoded([](Channel &c){ c.dmr_mode = 2; }), 0x21), 0x08, radio + ": DMR mode is 0x21 bits 2-3");
    checkInt(byteAt(encoded([](Channel &c){ c.through_mode = true; }), 0x21), 0x00, radio + ": through mode leaves 0x21 alone");
    checkInt(byteAt(encoded([](Channel &c){ c.through_mode = true; }), 0x34), 0x02, radio + ": through mode is 0x34 bit 1");
    checkInt(byteAt(encoded([](Channel &c){ c.dmr_mode = 3; }), 0x34), 0x00, radio + ": DMR mode leaves 0x34 alone");
    checkInt(byteAt(encoded([](Channel &c){
        c.work_alone = c.aprs_rx = c.slot_suit = c.sms_confirmation = true;
        c.dmr_mode = 1;
        c.time_slot = 1;
    }), 0x21), 0xb7, radio + ": all 0x21 fields together");

    auto decoded = [](int byte_0x21, int byte_0x34){
        QByteArray record(0x80, 0);
        record.replace(0, 4, QByteArray::fromHex("43800000"));
        record[0x21] = static_cast<char>(byte_0x21);
        record[0x34] = static_cast<char>(byte_0x34);
        Channel c;
        c.decode(record);
        return c;
    };
    Channel c = decoded(0x01, 0x00);
    check(c.time_slot == 1 && !c.sms_confirmation, radio + ": 0x21 bit 0 decodes as time slot 2");
    c = decoded(0x02, 0x00);
    check(c.time_slot == 0 && c.sms_confirmation, radio + ": 0x21 bit 1 decodes as SMS confirmation");
    c = decoded(0x08, 0x00);
    check(c.dmr_mode == 2 && !c.through_mode, radio + ": 0x21 bits 2-3 decode as DMR mode");
    c = decoded(0x00, 0x02);
    check(c.dmr_mode == 0 && c.through_mode, radio + ": 0x34 bit 1 decodes as through mode");
}

// Channels as 0.11.0 saved them. There dmr_mode_dcdm is 0x21 bits 2-3, dmr_mode is the 0x34 bit, and
// time_slot / sms_confirmation hold 0x21 bit 1 / bit 0. 0.11.0 wrote channel 7 as 0x21 = 0x06,
// 0x34 = 0x00 and channel 8 as 0x21 = 0x01, 0x34 = 0x02.
static const char legacy_channels[] = R"(<?xml version="1.0" encoding="UTF-8"?>
<Codeplug>
  <ChannelList>
    <Channel id="7" rx_frequency="43800000" offset="0" offset_direction="0" correct_frequency="0" name="DMR A"
      band_width="0" tx_power="2" channel_type="1" talkaround="0" call_confirmation="0" ptt_prohibit="0"
      custom_ctcss="0" ctcss_dcs_decode="0" ctcss_dcs_encode="0" ctcss_decode_tone="0" ctcss_encode_tone="0"
      dcs_decode_tone="0" dcs_encode_tone="0" contact_idx="3" radio_id_idx="0" squelch_mode="0" ptt_id="0"
      optional_signal="0" busy_lock="0" scan_list_idx="255" tone2_id_idx="0" tone5_id_idx="0" dtmf_id_idx="0"
      rx_color_code_idx="1" tx_color_code_idx="1" work_alone="0" slot_suit="0" dmr_mode_dcdm="1" time_slot="1"
      receive_group_call_list_idx="255" sms_confirmation="0" aes_encryption_idx="0" auto_scan="0"
      data_ack_disable="0" exclude_channel_roaming="0" dmr_mode="0" ranging="0" extend_encryption="0"
      send_talker_alias="0" sms_forbid="0" aes_random_key="0" aes_multiple_key="0" arc4_encryption_key_idx="0"
      analog_aprs_report_frequency_idx="0" reverse="0" aprs_rx="0" analog_aprs_ptt_mode="0"
      digital_aprs_ptt_mode="0" aprs_report_type="0" analog_aprs_mute="0" digital_aprs_report_channel="0"
      tone2_decode="0" r5tone_bot="0" r5tone_eot="0" digital_encryption="0" custom_scrambler="0"/>
    <Channel id="8" rx_frequency="43900000" offset="0" offset_direction="0" correct_frequency="0" name="DMR B"
      band_width="0" tx_power="2" channel_type="1" talkaround="0" call_confirmation="0" ptt_prohibit="0"
      custom_ctcss="0" ctcss_dcs_decode="0" ctcss_dcs_encode="0" ctcss_decode_tone="0" ctcss_encode_tone="0"
      dcs_decode_tone="0" dcs_encode_tone="0" contact_idx="4" radio_id_idx="0" squelch_mode="0" ptt_id="0"
      optional_signal="0" busy_lock="0" scan_list_idx="255" tone2_id_idx="0" tone5_id_idx="0" dtmf_id_idx="0"
      rx_color_code_idx="1" tx_color_code_idx="1" work_alone="0" slot_suit="0" dmr_mode_dcdm="0" time_slot="0"
      receive_group_call_list_idx="255" sms_confirmation="1" aes_encryption_idx="0" auto_scan="0"
      data_ack_disable="0" exclude_channel_roaming="0" dmr_mode="1" ranging="0" extend_encryption="0"
      send_talker_alias="0" sms_forbid="0" aes_random_key="0" aes_multiple_key="0" arc4_encryption_key_idx="0"
      analog_aprs_report_frequency_idx="0" reverse="0" aprs_rx="0" analog_aprs_ptt_mode="0"
      digital_aprs_ptt_mode="0" aprs_report_type="0" analog_aprs_mute="0" digital_aprs_report_channel="0"
      tone2_decode="0" r5tone_bot="0" r5tone_eot="0" digital_encryption="0" custom_scrambler="0"/>
  </ChannelList>
</Codeplug>
)";

static void checkLegacyChannelFile(){
    freshMemory(RadioModel::D878UVII_FW400);
    loadDocument(legacy_channels);
    const Channel *a = Memory::channels.at(7);
    check(a->dmr_mode == 1 && !a->through_mode, "legacy file: dmr_mode_dcdm is the DMR mode, dmr_mode is the through mode (channel 7)");
    check(a->time_slot == 0 && a->sms_confirmation, "legacy file: time_slot / sms_confirmation are swapped (channel 7)");
    checkInt(byteAt(Memory::channels.at(7)->encodeData(), 0x21), 0x06, "legacy file: channel 7 encodes to the bytes 0.11.0 wrote, 0x21");
    checkInt(byteAt(Memory::channels.at(7)->encodeData(), 0x34), 0x00, "legacy file: channel 7 encodes to the bytes 0.11.0 wrote, 0x34");
    const Channel *b = Memory::channels.at(8);
    check(b->dmr_mode == 0 && b->through_mode, "legacy file: dmr_mode_dcdm is the DMR mode, dmr_mode is the through mode (channel 8)");
    check(b->time_slot == 1 && !b->sms_confirmation, "legacy file: time_slot / sms_confirmation are swapped (channel 8)");
    checkInt(byteAt(Memory::channels.at(8)->encodeData(), 0x21), 0x01, "legacy file: channel 8 encodes to the bytes 0.11.0 wrote, 0x21");
    checkInt(byteAt(Memory::channels.at(8)->encodeData(), 0x34), 0x02, "legacy file: channel 8 encodes to the bytes 0.11.0 wrote, 0x34");
}

// A file written by the current code must come back unchanged, in the new attribute names.
static void checkSavedFile(){
    freshMemory(RadioModel::D878UVII_FW400);
    Channel *c = Memory::channels.at(5);
    c->rx_frequency = 43800000;
    c->channel_type = 1;
    c->name = "DMR C";
    c->dmr_mode = 2;
    c->through_mode = true;
    c->time_slot = 1;
    c->sms_confirmation = false;
    Channel *d = Memory::channels.at(6);
    d->rx_frequency = 43900000;
    d->channel_type = 1;
    d->name = "DMR D";
    d->dmr_mode = 3;
    d->through_mode = false;
    d->time_slot = 0;
    d->sms_confirmation = true;
    HotkeyKey *no_contact = Memory::hotkey->key_list.at(0);
    no_contact->mode = 0;
    no_contact->call_type = 1;
    no_contact->call_obj = 0xffffffff;
    HotkeyKey *contact = Memory::hotkey->key_list.at(1);
    contact->mode = 0;
    contact->call_type = 1;
    contact->digi_call_type = 0;
    contact->call_obj = 3;
    const QByteArray atd = saveAtd();
    check(atd.contains(" dmr_mode=\"2\"") && atd.contains(" through_mode=\"1\"") && !atd.contains("dmr_mode_dcdm"),
          "saved file: attributes dmr_mode and through_mode, no dmr_mode_dcdm");

    freshMemory(RadioModel::D878UVII_FW400);
    loadDocument(atd);
    c = Memory::channels.at(5);
    check(c->dmr_mode == 2 && c->through_mode && c->time_slot == 1 && !c->sms_confirmation, "saved file: channel 5 comes back");
    d = Memory::channels.at(6);
    check(d->dmr_mode == 3 && !d->through_mode && d->time_slot == 0 && d->sms_confirmation, "saved file: channel 6 comes back");
    checkInt(Memory::hotkey->key_list.at(0)->call_obj, 0xffffffff, "saved file: hot key without a contact stays without a contact");
    checkInt(Memory::hotkey->key_list.at(1)->call_obj, 3, "saved file: hot key contact index");
}

// The loader of a section stops on the first element after it, so the section that follows
// OptionalSettings in a file must still be read.
static void checkSectionAfterOptionalSettings(){
    freshMemory(RadioModel::D878UVII_FW400);
    loadDocument(R"(<?xml version="1.0" encoding="UTF-8"?>
<Codeplug>
  <OptionalSettings>
    <PowerOn poweron_interface="2"/>
  </OptionalSettings>
  <PrefabricatedSmsList>
    <Sms id="2" text="Bob"/>
  </PrefabricatedSmsList>
</Codeplug>
)");
    checkInt(Memory::optional_settings->poweron_interface, 2, "section after OptionalSettings: OptionalSettings is read");
    check(Memory::prefabricated_sms_list.at(2)->text == "Bob", "section after OptionalSettings: PrefabricatedSmsList is read",
          Memory::prefabricated_sms_list.at(2)->text);
}

// D878UVII general settings (block 0x2500000) and boot settings (block 0x2500600): qdmr
// D878UVCodeplug::GeneralSettingsElement and AnytoneCodeplug::BootSettingsElement.
static void checkOptionalSettingsLayout(){
    freshMemory(RadioModel::D878UVII_FW400);
    OptionalSettings &o = *Memory::optional_settings;
    o.poweron_display_1 = "TOP LINE";
    o.poweron_display_2 = "SECOND LINE";
    o.poweron_password_char = "1234";
    o.volume_bar = 5;
    o.default_startup_channel = 1;
    o.startup_zone_a = 2;
    o.startup_zone_b = 3;
    o.startup_channel_a = 4;
    o.startup_channel_b = 5;
    o.roaming_zone = 6;
    o.address_book_sent_with_code = 7;
    o.auto_repeater_1_max_freq_vhf = 0x01020304;
    o.auto_repeater_1_min_freq_uhf = 0x05060708;

    QByteArray b0(0xf0, 0), b600(0x30, 0), b1280(0x20, 0), b1400(0x100, 0);
    o.encode_D878UVII(b0, b600, b1280, b1400);
    checkBytes(b0.mid(0xd5, 8), QByteArray::fromHex("0700010203040506"), "encode: 0xd5 address book, 0xd7-0xdb startup, 0xdc roaming zone");
    checkBytes(b0.mid(0xc8, 8), QByteArray::fromHex("0403020108070605"), "encode: auto repeater 1 frequency words 0xc8-0xcf");
    checkBytes(b600.mid(0x00, 0xe), QByteArray("TOP LINE").leftJustified(0xe, '\0'), "encode: power-on line 1");
    checkBytes(b600.mid(0x10, 0xe), QByteArray("SECOND LINE").leftJustified(0xe, '\0'), "encode: power-on line 2 is not overwritten");
    checkBytes(b600.mid(0x20, 8), QByteArray("1234").leftJustified(8, '\0'), "encode: power-on password characters at 0x20");
    checkInt(byteAt(b0, 0x47), 5, "encode: volume bar in block 0x2500000");

    // what the decoder reads is what the encoder writes
    QByteArray d0(0xf0, 0), d600(0x30, 0), d1280(0x20, 0), d1400(0x100, 0);
    d0.replace(0xc8, 8, QByteArray::fromHex("0403020108070605"));
    d0.replace(0xd5, 8, QByteArray::fromHex("1100212223242531"));
    d0[0x47] = 0x41;
    d600.replace(0x10, 3, "ABC");
    d600.replace(0x20, 4, "9876");
    o.decode_D878UVII(d0, d600, d1280, d1400);
    checkInt(o.address_book_sent_with_code, 0x11, "decode: 0xd5 address book");
    checkInt(o.default_startup_channel, 0x21, "decode: 0xd7 startup channel");
    checkInt(o.startup_zone_a, 0x22, "decode: 0xd8 startup zone A");
    checkInt(o.startup_zone_b, 0x23, "decode: 0xd9 startup zone B");
    checkInt(o.startup_channel_a, 0x24, "decode: 0xda startup channel A");
    checkInt(o.startup_channel_b, 0x25, "decode: 0xdb startup channel B");
    checkInt(o.roaming_zone, 0x31, "decode: 0xdc roaming zone");
    checkInt(o.auto_repeater_1_max_freq_vhf, 0x01020304, "decode: auto repeater 1 max VHF 0xc8");
    checkInt(o.volume_bar, 0x41, "decode: volume bar 0x47");
    check(o.poweron_password_char == "9876", "decode: power-on password characters", o.poweron_password_char);

    QByteArray e0(0xf0, 0), e600(0x30, 0), e1280(0x20, 0), e1400(0x100, 0);
    o.encode_D878UVII(e0, e600, e1280, e1400);
    checkBytes(e0.mid(0xc8, 0x15), d0.mid(0xc8, 0x15), "decode then encode: 0xc8-0xdc");
    checkInt(byteAt(e0, 0x47), 0x41, "decode then encode: volume bar");
    checkBytes(e600.mid(0x10, 0x18), d600.mid(0x10, 0x18), "decode then encode: power-on line 2 and password");
}

// Hot key record (qdmr AnytoneCodeplug::HotKeyElement): byte 0 type (0 call, 1 menu), 2 call type
// (0 analog, 1 digital), 3 digital call type, 4-7 contact index (0xffffffff = none).
static void checkHotkeys(){
    freshMemory(RadioModel::D878UVII_FW400);

    // as in a plain `HotkeyKey key;`: members without an initializer keep what the memory held
    alignas(HotkeyKey) unsigned char storage[sizeof(HotkeyKey)];
    memset(storage, 0xaa, sizeof(storage));
    HotkeyKey *fresh = new (storage) HotkeyKey;
    check(fresh->talkgroup == nullptr, "a new hot key has no talk group", QString("talkgroup %1").arg(quintptr(fresh->talkgroup), 0, 16));
    fresh->~HotkeyKey();

    check(HotkeyKey::digi_call_type_names == QStringList({"Group Call", "Private Call", "All Call", "Hot Text", "Call Tip", "Status Message"}),
          "digital call type labels", HotkeyKey::digi_call_type_names.join("|"));

    Talkgroup *bob = Memory::talkgroups.at(3);
    bob->dmr_id = 1234;
    bob->name = "Bob";
    auto &keys = Memory::hotkey->key_list;
    keys.at(0)->mode = 0;  keys.at(0)->call_type = 1;  keys.at(0)->call_obj = 3;
    keys.at(1)->mode = 1;  keys.at(1)->call_type = 1;  keys.at(1)->call_obj = 3;
    keys.at(2)->mode = 0;  keys.at(2)->call_type = 0;  keys.at(2)->call_obj = 3;
    keys.at(3)->mode = 0;  keys.at(3)->call_type = 1;  keys.at(3)->call_obj = 0xffffffff;
    keys.at(4)->mode = 0;  keys.at(4)->call_type = 1;  keys.at(4)->call_obj = uint32_t(Memory::talkgroups.size());
    Memory::linkHotKeyRef();
    check(keys.at(0)->talkgroup == bob, "hot key: a digital call links its contact");
    check(keys.at(1)->talkgroup == nullptr, "hot key: a menu entry has no contact");
    check(keys.at(2)->talkgroup == nullptr, "hot key: an analog call has no contact");
    check(keys.at(3)->talkgroup == nullptr, "hot key: 0xffffffff is no contact");
    check(keys.at(4)->talkgroup == nullptr, "hot key: an index past the list is no contact");
    keys.at(0)->call_type = 0;
    Memory::linkHotKeyRef();
    check(keys.at(0)->talkgroup == nullptr, "hot key: the link is dropped when the call is no longer digital");
}

static int runChecks(){
    checkChannelBits(RadioModel::D878UVII_FW400, "D878UVII");
    checkChannelBits(RadioModel::D890UV_FW103, "D890UV");
    checkLegacyChannelFile();
    checkSavedFile();
    checkSectionAfterOptionalSettings();
    checkOptionalSettingsLayout();
    checkHotkeys();
    qInfo() << "checks run:" << checks_run << "failed:" << checks_failed;
    return checks_failed == 0 ? 0 : 1;
}

int main(int argc, char **argv){
    QCoreApplication app(argc, argv);
    if(argc > 1 && QString(argv[1]) == "checks") return runChecks();
    if(argc > 1 && QString(argv[1]).endsWith(".atd")){
        // show the APRS texts a codeplug file really loads (they used to come back empty)
        Memory::radio_model = RadioModel::D878UVII_FW400;
        Memory::init();
        Memory::initDigitalContacts();
        QFile f(argv[1]);
        if(!f.open(QIODevice::ReadOnly)){ qCritical() << "cannot open" << argv[1]; return 2; }
        QXmlStreamReader xml(&f);
        Memory::loadData(xml);
        auto *a = Memory::aprs_settings;
        qInfo().noquote() << "to_call:" << a->to_call << "ssid" << a->to_call_ssid << "| your_call:" << a->your_call << "ssid" << a->your_call_ssid
                          << "| path:" << a->digipeater_path << "| sending_text:" << a->sending_text << "| fix_1_lat:" << a->fix_1_lat;
        return 0;
    }
    const int seeds = argc > 1 ? QString(argv[1]).toInt() : 12;
    int failures = 0;
    std::map<QString, std::map<int, int>> lost;   // model -> offset -> seeds that lost it
    const std::pair<RadioModel, QString> models[] = {
        {RadioModel::D878UVII_FW400, "D878UVII"}, {RadioModel::D890UV_FW103, "D890UV"}};
    for(const auto &[model, name] : models){
        for(int seed = 1; seed <= seeds; seed++){
            std::mt19937 rng(seed * 7919u);
            MemDevice src;
            for(int i = 0; i < src.image.size(); i++){
                // printable ASCII keeps strings XML-safe; most numeric fields become non-zero
                src.image[i] = char(0x30 + rng() % 0x4a);
            }
            Memory::radio_model = model;
            Memory::init();
            src.readOtherData();
            Memory::linkReferences();

            MemDevice a;
            a.writeOtherData();
            const QByteArray xml_bytes = saveAtd();

            Memory::radio_model = model;
            Memory::init();
            QXmlStreamReader xml(xml_bytes);
            Memory::loadData(xml);
            Memory::radio_model = model;
            Memory::linkReferences();

            MemDevice b;
            b.writeOtherData();

            const int n = std::min(a.image.size(), b.image.size());
            int diff = 0;
            for(int i = 0; i < n; i++){
                if(a.image[i] != b.image[i]){ lost[name][i]++; diff++; }
            }
            if(diff) failures++;
            if(diff && seed == 1 && qEnvironmentVariableIsSet("XR_DEBUG")){
                for(int i = 0; i < n; i++) if(a.image[i] != b.image[i]){
                    qInfo().noquote() << name << QString("first diff 0x%1").arg(i, 0, 16)
                        << "before:" << a.image.mid(i - i % 16, 32).toHex(' ') << "after:" << b.image.mid(i - i % 16, 32).toHex(' ');
                    break;
                }
            }
        }
    }
    for(const auto &[name, offsets] : lost){
        qInfo().noquote() << name << ": bytes lost through the .atd file:" << int(offsets.size());
        // group neighbouring offsets
        int start = -1, prev = -2;
        for(const auto &[off, cnt] : offsets){
            if(off != prev + 1){
                if(start >= 0) qInfo().noquote() << QString("   0x%1-0x%2").arg(start, 0, 16).arg(prev, 0, 16);
                start = off;
            }
            prev = off;
        }
        if(start >= 0) qInfo().noquote() << QString("   0x%1-0x%2").arg(start, 0, 16).arg(prev, 0, 16);
    }
    qInfo() << "seeds with differences:" << failures << "of" << seeds * 2;
    return failures == 0 ? 0 : 1;
}
