// anytone-cli: headless codeplug automation (no GUI), same code paths as the desktop app.
// Commands, input file formats and exit codes: cli/README.md.
#include <QCoreApplication>
#include <QFile>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <QDebug>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTextStream>
#define OUT QTextStream(stdout)
#include "device.h"
#include "csv.h"
#include "firmware_command.h"
#include "memory/optional_settings.h"
#include "build_inputs.h"
#include "codeplug_snapshot.h"
#include "settings_patch.h"
#include "memory/friends.h"
#include "memory/hotkey.h"
#include "memory/prefabricated_sms.h"

using namespace Anytone;

static const char *kModel = "ID878UV2", *kFw = "V101";
static const int kFailed = 1, kRefused = 2;   // exit codes besides 0: a run that failed, a command line or codeplug that was refused

// In-memory stand-in for the radio: `dryrun` and the check before `write` run the real encoder and decoder on it.
class MemDevice : public Device {
public:
    QByteArray image = QByteArray(0x8000000, char(0xff));
    QByteArray readMemoryAddress(int a, int l) override { return image.mid(a, l); }
    void writeMemoryAddress(int a, QByteArray d) override { image.replace(a, d.size(), d); }
    std::vector<QString> readDeviceInfo() override { return {QString(kModel), QString(kFw)}; }
};

static bool loadAtd(const QString &path){
    Memory::radio_model = RadioModel::D878UVII_FW400;
    Memory::init();
    Memory::initDigitalContacts();
    QFile f(path);
    if(!f.open(QIODevice::ReadOnly)){ qCritical().noquote() << "cannot open" << path; return false; }
    QXmlStreamReader xml(&f);
    Memory::loadData(xml);
    Memory::radio_model = RadioModel::D878UVII_FW400;
    if(xml.hasError()){ qCritical().noquote() << path << ": XML error:" << xml.errorString(); return false; }
    return true;
}
// Output files are written all or nothing: a failed run leaves no truncated file and keeps the old one.
static bool saveFile(const QString &path, const QByteArray &data){
    QSaveFile f(path);
    if(!f.open(QIODevice::WriteOnly) || f.write(data) != data.size() || !f.commit()){ qCritical().noquote() << "cannot write" << path << f.errorString(); return false; }
    return true;
}
static bool saveAtd(const QString &path){
    QSaveFile f(path);
    if(!f.open(QIODevice::WriteOnly)){ qCritical().noquote() << "cannot write" << path << f.errorString(); return false; }
    QXmlStreamWriter xml(&f);
    xml.setAutoFormatting(true);
    Memory::saveData(xml);
    if(xml.hasError() || !f.commit()){ qCritical().noquote() << "cannot write" << path << f.errorString(); return false; }
    return true;
}
// Looks at an output path before anything slow or risky starts, leaving nothing behind.
static bool canWrite(const QString &path){
    QSaveFile probe(path);
    const bool ok = probe.open(QIODevice::WriteOnly);
    probe.cancelWriting();
    if(!ok) qCritical().noquote() << "cannot write" << path << probe.errorString();
    return ok;
}
static int usedChannels(){ int n = 0; for(Channel *c : Memory::channels) if(c->rx_frequency > 0) n++; return n; }
static int usedZones(){ int n = 0; for(Zone *z : Memory::zones) if(!z->name.isEmpty()) n++; return n; }
static int usedTalkgroups(){ int n = 0; for(Talkgroup *t : Memory::talkgroups) if(t->dmr_id != 0) n++; return n; }
static void summary(){
    OUT << QString("channels: %1  zones: %2  talkgroups: %3\n").arg(usedChannels()).arg(usedZones()).arg(usedTalkgroups());
    for(Zone *z : Memory::zones) if(!z->name.isEmpty())
        OUT << QString("  zone '%1': %2 channels\n").arg(z->name).arg(z->channels.size());
}
static QString arg(const QStringList &a, const QString &flag){
    int i = a.indexOf(flag);
    return (i >= 0 && i + 1 < a.size()) ? a.at(i + 1) : QString();
}

static void usage(FILE *to){
    QTextStream(to) <<
        "usage: anytone-cli <command> ...   (input formats, workflow, exit codes: cli/README.md)\n"
        "  read   <port> <out.atd>                          radio -> codeplug file\n"
        "  peek   <port> <out.bin> <hexaddr:hexlen>...      raw memory dump, read only\n"
        "  new    <out.atd>                                 factory-default codeplug\n"
        "  build  <in.atd> <out.atd> [--clear-channels] [--channels f.csv] [--settings f.json] ...\n"
        "  dryrun <in.atd> [--fields] [--dump image.bin]    encode, decode, compare; exit 1 on any difference\n"
        "  write  <port> <in.atd> --yes                     dryrun check, then program the radio\n"
        << kFirmwareUsage;
}
// Every argument behind the positional ones must be a known flag with its value. A typo must not silently drop an input.
static bool checkFlags(const QStringList &rest, const QStringList &withValue, const QStringList &switches){
    QSet<QString> seen;
    for(int i = 0; i < rest.size(); i++){
        const QString &f = rest[i];
        if(!switches.contains(f) && !withValue.contains(f)){ qCritical().noquote() << "unknown argument" << f; return false; }
        if(seen.contains(f)){ qCritical().noquote() << f << "given twice"; return false; }
        seen.insert(f);
        if(withValue.contains(f) && (++i >= rest.size() || rest[i].startsWith("--"))){ qCritical().noquote() << f << "needs a value"; return false; }
    }
    return true;
}

static int zoneIndex(const QString &name){
    for(int i = 0; i < Memory::zones.size(); i++) if(Memory::zones[i]->name == name) return i;
    return -1;
}
// Startup / memory / priority zone and channel settings by NAME. Channel is a member of the chosen zone.
static bool applySettings(const QStringList &a){
    OptionalSettings *o = Memory::optional_settings;
    bool ok = true;
    auto zoneOpt = [&](const QString &flag, uint8_t &dst, int bias = 0){
        const QString n = arg(a, flag); if(n.isEmpty()) return;
        int z = zoneIndex(n); if(z < 0){ qCritical().noquote() << flag << ": unknown zone" << n; ok = false; return; }
        dst = z + bias;
    };
    auto chanOpt = [&](const QString &flag, uint8_t zone_idx, uint8_t &dst){
        const QString n = arg(a, flag); if(n.isEmpty()) return;
        Zone *z = zone_idx < Memory::zones.size() ? Memory::zones[zone_idx] : nullptr;
        int k = -1;
        if(z) for(int i = 0; i < z->channels.size(); i++) if(z->channels[i]->name == n){ k = i; break; }
        if(k < 0){ qCritical().noquote() << flag << ": channel" << n << "is not a member of the selected zone"; ok = false; return; }
        dst = k;
    };
    zoneOpt("--startup-zone-a", o->startup_zone_a);   zoneOpt("--startup-zone-b", o->startup_zone_b);
    chanOpt("--startup-channel-a", o->startup_zone_a, o->startup_channel_a);
    chanOpt("--startup-channel-b", o->startup_zone_b, o->startup_channel_b);
    zoneOpt("--mem-zone-a", o->mem_zone_a);           zoneOpt("--mem-zone-b", o->mem_zone_b);
    zoneOpt("--priority-zone-a", o->priority_zone_a, 1); zoneOpt("--priority-zone-b", o->priority_zone_b, 1);   // kept as zone id + 1, 0 = off
    if(!arg(a, "--startup-zone-a").isEmpty() || !arg(a, "--startup-zone-b").isEmpty()) o->default_startup_channel = 1;
    return ok;
}

// --friends f.csv ("Name,DMR ID"): the friend list is the Call Alert bit 4 of digital contacts (see memory/friends.h).
static bool importFriends(const QString &path){
    QFile f(path);
    if(!f.open(QIODevice::ReadOnly)){ qCritical().noquote() << "cannot open" << path; return false; }
    QList<Friends::Entry> entries; QString err;
    if(!Friends::parseCsv(f.readAll(), entries, err) || !Friends::apply(Memory::digital_contacts, entries, err)){ qCritical().noquote() << path << ":" << err; return false; }
    OUT << QString("friends: %1\n").arg(entries.size());
    return true;
}
static QSet<QString> friendSet(){
    QSet<QString> s;
    for(DigitalContact *c : Memory::digital_contacts) if(Friends::isFriend(*c)) s.insert(QString("%1|%2").arg(c->radio_id).arg(c->name));
    return s;
}
// Decode the contacts that dryrun encoded into its image; require the same friend list.
static bool friendsRoundTrip(MemDevice &d, const QSet<QString> &want){
    if(want.isEmpty()) return true;
    Memory::initDigitalContacts();
    d.readDigitalContacts();
    const QSet<QString> got = friendSet();
    OUT << QString("friends after round trip: %1 (expected %2)\n").arg(got.size()).arg(want.size());
    return got == want;
}

// Encodes the loaded codeplug into an in-memory radio image with the encoder `write` uses, decodes the image and compares
// every field by name. Leaves the decoded copy in memory.
static bool roundTrip(const QString &dumpPath, bool listFields){
    const int ch = usedChannels(), zn = usedZones();
    const QSet<QString> friendsWant = friendSet();
    const QStringList fieldsBefore = CodeplugSnapshot::take();
    MemDevice d;
    d.writeOtherData();
    if(!friendsWant.isEmpty()) d.writeDigitalContacts();
    if(!dumpPath.isEmpty() && !saveFile(dumpPath, d.image)) return false;
    Memory::init(); Memory::initDigitalContacts();
    Memory::radio_model = RadioModel::D878UVII_FW400;
    d.readOtherData();
    OUT << "after encode+decode round trip:\n";
    summary();
    const QStringList fieldsAfter = CodeplugSnapshot::take();
    bool fieldsOk = true;
    for(const QString &l : fieldsBefore) if(!fieldsAfter.contains(l)){ OUT << "DROPPED  " << l << "\n"; fieldsOk = false; }
    for(const QString &l : fieldsAfter) if(!fieldsBefore.contains(l)){ OUT << "CHANGED  " << l << "\n"; fieldsOk = false; }
    if(listFields) for(const QString &l : fieldsAfter) OUT << "field " << l << "\n";
    const bool ok = fieldsOk && usedChannels() == ch && usedZones() == zn && friendsRoundTrip(d, friendsWant);
    OUT << (ok ? "OK: channels, zones, lists and settings survive the round trip\n" : "MISMATCH after round trip\n");
    return ok;
}

// Opens the port and checks that the radio is the supported model. Only read, peek and write get here.
static bool connectRadio(SerialDevice &d, const QString &port){
    if(!d.connect(port)){ qCritical().noquote() << "cannot connect to" << port; return false; }
    const auto info = d.readDeviceInfo();
    if(info.size() < 2 || info[0] != kModel || info[1] != kFw){ qCritical().noquote() << "unsupported radio/firmware, need" << kModel << kFw; d.endProgMode(); return false; }
    return true;
}

int main(int argc, char **argv){
    QCoreApplication app(argc, argv);
    const QStringList a = app.arguments().mid(1);
    if(a.isEmpty()){ usage(stderr); return kRefused; }
    const QString cmd = a[0];
    if(cmd == "help" || cmd == "--help" || cmd == "-h"){ usage(stdout); return 0; }

    if(cmd == "ports" && a.size() == 1) return portsCommand();
    if(cmd == "firmware") return firmwareCommand(a);

    if(cmd == "read" && a.size() == 3){
        if(!canWrite(a[2])) return kFailed;
        SerialDevice d;
        if(!connectRadio(d, a[1])) return kFailed;
        Memory::radio_model = RadioModel::D878UVII_FW400;
        d.readOtherData();
        const bool complete = d.is_alive;
        d.endProgMode();
        if(!complete){ qCritical() << "the radio stopped answering during the read, nothing saved"; return kFailed; }
        summary();
        return saveAtd(a[2]) ? 0 : kFailed;
    }
    // Read-only raw dump: peek <port> <out.bin> <hexaddr:hexlen>... writes each range back to back, nothing else.
    if(cmd == "peek" && a.size() >= 4){
        QList<QPair<int, int>> ranges;
        for(const QString &r : a.mid(3)){
            bool ok1 = false, ok2 = false;
            const QStringList p = r.split(':');
            const int addr = p.value(0).toInt(&ok1, 16), len = p.value(1).toInt(&ok2, 16);
            if(p.size() != 2 || !ok1 || !ok2 || len <= 0 || len > 0x10000 || addr % 0x10 || len % 0x10 || addr > 0x7fffffff - len){
                qCritical().noquote() << "bad range" << r << "(want hexaddr:hexlen, 16-byte aligned, len <= 10000)"; return kRefused;
            }
            ranges.append({addr, len});
        }
        if(!canWrite(a[2])) return kFailed;
        SerialDevice d;
        if(!connectRadio(d, a[1])) return kFailed;
        QByteArray dump;
        for(const auto &r : ranges){
            const QByteArray b = d.readMemory(r.first, r.second);
            if(b.size() != r.second){ qCritical().noquote() << "short read at" << QString::number(r.first, 16); d.endProgMode(); return kFailed; }
            dump += b;
        }
        d.endProgMode();
        if(!saveFile(a[2], dump)) return kFailed;
        OUT << "peek finished\n";
        return 0;
    }
    if(cmd == "new" && a.size() == 2){
        Memory::radio_model = RadioModel::D878UVII_FW400;
        Memory::init(); Memory::initDigitalContacts(); Memory::setDefaults();
        return saveAtd(a[1]) ? 0 : kFailed;
    }
    if(cmd == "build" && a.size() >= 3){
        if(!checkFlags(a.mid(3), {"--channels", "--talkgroups", "--zones", "--scanlists", "--radio-ids", "--rxgroups", "--roaming-channels", "--roaming-zones",
                                  "--settings", "--contacts", "--fm-broadcast", "--hotkeys", "--sms", "--friends",
                                  "--startup-zone-a", "--startup-channel-a", "--startup-zone-b", "--startup-channel-b",
                                  "--mem-zone-a", "--mem-zone-b", "--priority-zone-a", "--priority-zone-b"}, {"--clear-channels"})) return kRefused;
        if(!loadAtd(a[1])) return kFailed;
        if(a.contains("--clear-channels")){
            for(Channel *c : Memory::channels) c->clear();
            for(Zone *z : Memory::zones){ z->name.clear(); z->channels.clear(); z->temp_member_channels.clear(); z->temp_member_channel_idxs.clear(); z->hide = false; }
        }
        // order matters: talkgroups -> channels -> zones (zones link to channels by name + frequencies)
        const auto names = BuildInputs::captureListNames();
        BuildInputs::markChannelsNotInCsv();
        QMap<CsvList::ListType, QString> m;
        if(!arg(a, "--talkgroups").isEmpty()) m[CsvList::TalkGroups] = arg(a, "--talkgroups");
        if(!arg(a, "--channels").isEmpty())   m[CsvList::Channel] = arg(a, "--channels");
        if(!arg(a, "--zones").isEmpty())      m[CsvList::Zone] = arg(a, "--zones");
        if(!arg(a, "--radio-ids").isEmpty())  m[CsvList::RadioIdList] = arg(a, "--radio-ids");
        if(!arg(a, "--rxgroups").isEmpty())   m[CsvList::ReceiveGroupCallList] = arg(a, "--rxgroups");
        if(!arg(a, "--roaming-channels").isEmpty()) m[CsvList::RoamingChannel] = arg(a, "--roaming-channels");
        if(!arg(a, "--roaming-zones").isEmpty())    m[CsvList::RoamingZone] = arg(a, "--roaming-zones");
        CsvList csv(m);
        if(!csv.load()){ qCritical() << "CSV import failed"; return kFailed; }
        const bool scanListsGiven = !arg(a, "--scanlists").isEmpty();
        if(scanListsGiven){
            if(!BuildInputs::importScanLists(arg(a, "--scanlists"))) return kFailed;
            Memory::linkReferences();
        }
        if((!arg(a, "--channels").isEmpty() || scanListsGiven) && !BuildInputs::resolveChannelLinks(names, scanListsGiven)) return kFailed;
        if(!arg(a, "--zones").isEmpty() && !BuildInputs::checkZones()) return kFailed;
        QString settingsErr; QStringList settingsDiff;
        if(!arg(a, "--settings").isEmpty()){
            if(!CliSettings::applyJson(arg(a, "--settings"), settingsErr, settingsDiff)){ qCritical().noquote() << "--settings:" << settingsErr; return kFailed; }
            for(const QString &d : settingsDiff) OUT << "setting " << d << "\n";
        }
        const bool zoneFromFile = !settingsDiff.filter(QRegularExpression("^optional\\.roaming_zone:")).isEmpty();
        if(!BuildInputs::restoreListNames(names, !arg(a, "--radio-ids").isEmpty(), !arg(a, "--rxgroups").isEmpty(), !arg(a, "--roaming-zones").isEmpty(), zoneFromFile)) return kFailed;
        if(!arg(a, "--contacts").isEmpty()){
            if(!BuildInputs::importContacts(arg(a, "--contacts"))) return kFailed;
            int n = 0; for(DigitalContact *c : Memory::digital_contacts) if(c->radio_id) n++;
            OUT << QString("contacts: %1 (stored in the .atd; `write` does not send them, use contacts-tool)\n").arg(n);
        }
        if(!arg(a, "--fm-broadcast").isEmpty()){
            if(!BuildInputs::importFmBroadcast(arg(a, "--fm-broadcast"))) return kFailed;
            int n = 0; for(int i = 0; i < 100; i++) if(Memory::fm_channels.at(i)->frequency > 0) n++;
            OUT << QString("fm broadcast channels: %1\n").arg(n);
        }
        if(!arg(a, "--sms").isEmpty()){
            if(!BuildInputs::importSms(arg(a, "--sms"))) return kFailed;
            int n = 0; for(PrefabricatedSms *m : Memory::prefabricated_sms_list) if(!m->text.isEmpty()) n++;
            OUT << QString("prefab sms: %1\n").arg(n);
        }
        if(!arg(a, "--hotkeys").isEmpty() && !BuildInputs::importHotkeys(arg(a, "--hotkeys"))) return kFailed;
        if(!applySettings(a)) return kFailed;
        if(!arg(a, "--friends").isEmpty() && !importFriends(arg(a, "--friends"))) return kFailed;
        summary();
        return saveAtd(a[2]) ? 0 : kFailed;
    }
    if(cmd == "dryrun" && a.size() >= 2){
        if(!checkFlags(a.mid(2), {"--dump"}, {"--fields"})) return kRefused;
        if(!loadAtd(a[1])) return kFailed;
        return roundTrip(arg(a, "--dump"), a.contains("--fields")) ? 0 : kFailed;
    }
    if(cmd == "write" && a.size() >= 3){
        if(!checkFlags(a.mid(3), {}, {"--yes"})) return kRefused;
        if(!a.contains("--yes")){ qCritical() << "refusing to write without --yes"; return kRefused; }
        if(!loadAtd(a[2])) return kFailed;
        if(usedChannels() == 0){ qCritical() << "refusing: codeplug has no channels"; return kRefused; }
        if(!roundTrip(QString(), false)){ qCritical() << "refusing: the codeplug does not survive the encode/decode check above, nothing was sent"; return kRefused; }
        if(!loadAtd(a[2])) return kFailed;   // the check left its decoded copy in memory
        SerialDevice d;
        if(!connectRadio(d, a[1])) return kFailed;
        d.writeOtherData();
        const bool complete = d.is_alive;
        d.endProgMode();
        if(!complete){ qCritical() << "the radio stopped answering during the write; it may hold a partial codeplug, power-cycle it and write again"; return kFailed; }
        OUT << "write finished\n";
        return 0;
    }
    qCritical() << "bad arguments";
    usage(stderr);
    return kRefused;
}
