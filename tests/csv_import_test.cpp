// Headless test for the CSV import (desktop/src/csv.cpp) and for the Quick Text (prefabricated SMS) layout
// that Device (desktop/src/device.cpp) writes and reads.
//
// CSV files are written to a temporary folder and loaded through CsvList. The Quick Text layout is checked byte
// by byte in an in-memory radio image. No radio is touched.
//
// Usage: csv-import-test [case ...]     no argument runs every case; "list" prints their names
// Build: cmake -B build -DANYTONE_BUILD_TESTS=ON && cmake --build build --target csv-import-test
//        ctest --test-dir build/tests --output-on-failure -R csv-import

#include <QCoreApplication>
#include <QDebug>
#include <QFile>
#include <QTemporaryDir>
#include <cstdio>
#include <functional>
#include "csv.h"
#include "device.h"

using namespace Anytone;

static int g_failures = 0;
static int g_checks = 0;
#define CHECK(cond, msg) do { g_checks++; if(!(cond)){ g_failures++; \
    fprintf(stderr, "FAIL: %s (%s) at line %d\n", QString(msg).toLocal8Bit().constData(), #cond, __LINE__); } } while(0)

// qCritical output of the case under test; everything else the code logs is dropped.
static QStringList g_critical;
static void captureMessages(QtMsgType type, const QMessageLogContext &, const QString &message){
    if(type == QtCriticalMsg) g_critical << message;
}

static QTemporaryDir *g_dir = nullptr;
static int g_files = 0;
static QString writeFile(const QString &text){
    const QString path = g_dir->filePath(QString("file%1.csv").arg(g_files++));
    QFile f(path);
    if(!f.open(QIODevice::WriteOnly) || f.write(text.toUtf8()) < 0){
        fprintf(stderr, "cannot write %s\n", qPrintable(path));
        exit(2);
    }
    return path;
}

static void freshMemory(){
    Memory::radio_model = RadioModel::D878UVII_FW400;
    Memory::init();
    g_critical.clear();
}

static bool loadCsv(CsvList &csv, CsvList::ListType type, const QString &text){
    return csv.load(QMap<CsvList::ListType, QString>{{type, writeFile(text)}});
}
static bool anyContains(const QStringList &lines, const QString &needle){
    for(const QString &l : lines) if(l.contains(needle)) return true;
    return false;
}

// ---------------------------------------------------------------------------------------------------------------
// Channels
// ---------------------------------------------------------------------------------------------------------------
static void setChannel(int idx, const QString &name, const QString &mhz){
    Channel *ch = Memory::channels.at(idx);
    ch->name = name;
    ch->setFrequencyStr(mhz, mhz);
}

static void casePttProhibit(){
    freshMemory();
    CsvList csv;
    CHECK(loadCsv(csv, CsvList::Channel,
        "No.,Channel Name,Receive Frequency,Transmit Frequency,Channel Type,PTT Prohibit,Reverse\n"
        "1,Listen Only,446.00000,446.00000,A-Analog,On,Off\n"
        "2,Reversed,446.01250,446.01250,A-Analog,Off,On\n"), "channel import succeeds");
    CHECK(Memory::channels.at(0)->ptt_prohibit, "PTT Prohibit On sets ptt_prohibit");
    CHECK(!Memory::channels.at(0)->reverse, "PTT Prohibit On leaves reverse alone");
    CHECK(!Memory::channels.at(1)->ptt_prohibit, "PTT Prohibit Off leaves ptt_prohibit clear");
    CHECK(Memory::channels.at(1)->reverse, "Reverse On sets reverse");

    // an export without a Reverse column must not turn PTT Prohibit into Reverse
    freshMemory();
    CsvList without_reverse;
    CHECK(loadCsv(without_reverse, CsvList::Channel,
        "No.,Channel Name,Receive Frequency,Transmit Frequency,Channel Type,PTT Prohibit\n"
        "1,Listen Only,446.00000,446.00000,A-Analog,On\n"), "channel import without Reverse column succeeds");
    CHECK(Memory::channels.at(0)->ptt_prohibit && !Memory::channels.at(0)->reverse, "PTT Prohibit On sets only ptt_prohibit");
}

static const char *kOptionalHeader =
    "No.,Channel Name,Receive Frequency,Transmit Frequency,Channel Type,APRS Report Type,Digital APRS Report Channel,"
    "Exclude Roaming,DMR Mode,SMS Confirmation\n";

static void caseChannelOptionalColumns(){
    // Columns absent from an older CSV: the channel keeps what it had.
    freshMemory();
    Channel *ch = Memory::channels.at(0);
    ch->aprs_report_type = 2; ch->digital_aprs_report_channel = 5; ch->exclude_channel_roaming = true;
    ch->dmr_mode = 3; ch->sms_confirmation = true;
    {
        CsvList csv;
        CHECK(loadCsv(csv, CsvList::Channel,
            "No.,Channel Name,Receive Frequency,Transmit Frequency,Channel Type\n"
            "1,Old Format,446.00000,446.00000,D-Digital\n"), "CSV without the optional columns imports");
        CHECK(ch->aprs_report_type == 2 && ch->digital_aprs_report_channel == 5 && ch->exclude_channel_roaming
              && ch->dmr_mode == 3 && ch->sms_confirmation, "absent columns leave the channel as it was");
    }
    // Empty and blank cells mean "not set".
    {
        CsvList csv;
        CHECK(loadCsv(csv, CsvList::Channel, QString(kOptionalHeader) + "1,Blank Cells,446.00000,446.00000,D-Digital,,  ,,,\n"),
              "empty optional cells import");
        CHECK(ch->aprs_report_type == 2 && ch->digital_aprs_report_channel == 5 && ch->exclude_channel_roaming
              && ch->dmr_mode == 3 && ch->sms_confirmation, "empty cells leave the channel as it was");
    }
    // Every value of every column, once.
    struct Row { const char *report, *aprs_channel, *exclude, *mode, *sms; int type, channel; bool exclude_on; int dmr_mode; bool sms_on; };
    const Row rows[] = {
        {"Off",     "1", "Off", "DMO Simplex",      "Off", 0, 0, false, 0, false},
        {"Analog",  "2", "On",  "Repeater",         "On",  1, 1, true,  1, true},
        {"Digital", "8", "Off", "DCDM/Double Slot", "Off", 2, 7, false, 2, false},
        {"digital", "3", "on",  "dcdm ts split",    "ON",  2, 2, true,  3, true},    // case does not matter
        {"Off",     "4", "Off", "Simplex",          "Off", 0, 3, false, 0, false},   // older name of DMO Simplex
        {"Analog",  " 5 ", " On ", " Repeater ",    " On ", 1, 4, true, 1, true},    // cells are trimmed
    };
    for(const Row &r : rows){
        freshMemory();
        CsvList csv;
        const QString csvText = QString(kOptionalHeader) + QString("1,Values,446.00000,446.00000,D-Digital,%1,%2,%3,%4,%5\n")
                                    .arg(r.report, r.aprs_channel, r.exclude, r.mode, r.sms);
        CHECK(loadCsv(csv, CsvList::Channel, csvText), QString("imports: %1").arg(csvText));
        Channel *c = Memory::channels.at(0);
        const QString what = QString("%1/%2/%3/%4/%5").arg(r.report, r.aprs_channel, r.exclude, r.mode, r.sms);
        CHECK(c->aprs_report_type == r.type, "APRS Report Type " + what);
        CHECK(c->digital_aprs_report_channel == r.channel, "Digital APRS Report Channel " + what);
        CHECK(c->exclude_channel_roaming == r.exclude_on, "Exclude Roaming " + what);
        CHECK(c->dmr_mode == r.dmr_mode, "DMR Mode " + what);
        CHECK(c->sms_confirmation == r.sms_on, "SMS Confirmation " + what);
    }
    // A value that does not parse fails the import and names the channel and the column.
    struct BadCell { const char *column; const char *row; };
    const BadCell bad[] = {
        {"APRS Report Type",           "Bogus,1,Off,Repeater,Off"},
        {"Digital APRS Report Channel", "Off,0,Off,Repeater,Off"},
        {"Digital APRS Report Channel", "Off,9,Off,Repeater,Off"},
        {"Digital APRS Report Channel", "Off,two,Off,Repeater,Off"},
        {"Exclude Roaming",            "Off,1,Maybe,Repeater,Off"},
        {"DMR Mode",                   "Off,1,Off,Hybrid,Off"},
        {"SMS Confirmation",           "Off,1,Off,Repeater,2"},
    };
    for(const BadCell &b : bad){
        freshMemory();
        CsvList csv;
        const QString csvText = QString(kOptionalHeader) + QString("7,Bad Cell,446.00000,446.00000,D-Digital,%1\n").arg(b.row);
        CHECK(!loadCsv(csv, CsvList::Channel, csvText), QString("rejected: %1").arg(csvText));
        CHECK(csv.errors.size() == 1 && csv.errors.first().contains(QString("invalid %1").arg(b.column))
              && csv.errors.first().contains("channel 7 'Bad Cell'"), QString("error names the column %1: %2").arg(b.column, csv.errors.join("|")));
        CHECK(anyContains(g_critical, QString("invalid %1").arg(b.column)), "the error is logged with qCritical");
    }
}

static void caseZoneChannelSelection(){
    freshMemory();
    setChannel(0, "Ch0", "446.00000"); setChannel(1, "Ch1", "446.01250"); setChannel(2, "Ch2", "446.02500");
    Zone *zone = Memory::zones.at(0);
    zone->a_channel_idx = 2;   // stale index of the codeplug in memory
    zone->b_channel_idx = 1;
    const QString members = "Ch0|Ch1|Ch2,446.00000|446.01250|446.02500,446.00000|446.01250|446.02500";
    {
        CsvList csv;
        CHECK(loadCsv(csv, CsvList::Zone,
            "No.,Zone Name,Zone Hide,Zone Channel Member,Zone Channel Member RX Frequency,Zone Channel Member TX Frequency\n"
            "1,Local,0," + members + "\n"), "zone import without A and B channel succeeds");
        CHECK(zone->channels.size() == 3, "the three members are linked");
        CHECK(zone->a_channel_idx == 0 && zone->b_channel_idx == 0, "a re-import resets the A and B channel index");
    }
    {
        CsvList csv;
        CHECK(loadCsv(csv, CsvList::Zone,
            "No.,Zone Name,Zone Hide,Zone Channel Member,Zone Channel Member RX Frequency,Zone Channel Member TX Frequency,"
            "A Channel,A Channel RX Frequency,A Channel TX Frequency,B Channel,B Channel RX Frequency,B Channel TX Frequency\n"
            "1,Local,0," + members + ",Ch2,446.02500,446.02500,Ch1,446.01250,446.01250\n"), "zone import with A and B channel succeeds");
        CHECK(zone->a_channel_idx == 2 && zone->b_channel_idx == 1, "A and B channel are found by name and frequency");
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Lists that are filled in file order and referred to by name
// ---------------------------------------------------------------------------------------------------------------
using Digest = std::function<QString()>;
struct Bad { const char *what; QString csv; const char *message; };

// Every bad file must fail load(), say why with qCritical and leave the list unchanged.
static void expectRejected(CsvList::ListType type, const Digest &digest, const QVector<Bad> &bad){
    for(const Bad &b : bad){
        const QString before = digest();
        g_critical.clear();
        CsvList csv;
        CHECK(!loadCsv(csv, type, b.csv), QString("load() fails for ") + b.what);
        CHECK(anyContains(csv.errors, b.message), QString(b.what) + ": errors say '" + b.message + "', got: " + csv.errors.join(" | "));
        CHECK(anyContains(g_critical, b.message), QString(b.what) + ": the message is logged with qCritical");
        CHECK(digest() == before, QString(b.what) + ": the list in memory is left as it was");
    }
}

static QString rows(int count, const std::function<QString(int)> &row){
    QString out;
    for(int i = 0; i < count; i++) out += row(i) + "\n";
    return out;
}

// --- radio ids -------------------------------------------------------------------------------------------------
static QString digestRadioIds(){
    QStringList parts;
    for(RadioId *r : Memory::radioids) parts << QString("%1:%2:%3").arg(r->id).arg(r->dmr_id).arg(r->name);
    return parts.join(",");
}
static void seedRadioIds(){
    for(int i = 0; i < 5; i++){ Memory::radioids.at(i)->dmr_id = 900 + i; Memory::radioids.at(i)->name = QString("Stale %1").arg(i); }
}
static void caseRadioIds(){
    freshMemory();
    seedRadioIds();
    {
        CsvList csv;
        // the No. column is not used: rows fill the slots in file order
        CHECK(loadCsv(csv, CsvList::RadioIdList, "No.,Radio ID,Name\n250,3100001,N0CALL\n0,3100002,N0CALL Portable\nx,16777215,Bob\n"), "radio id import succeeds");
        CHECK(csv.errors.isEmpty(), "no errors");
        CHECK(Memory::radioids.at(0)->dmr_id == 3100001 && Memory::radioids.at(0)->name == "N0CALL", "first row in slot 1");
        CHECK(Memory::radioids.at(1)->dmr_id == 3100002 && Memory::radioids.at(1)->name == "N0CALL Portable", "second row in slot 2");
        CHECK(Memory::radioids.at(2)->dmr_id == 16777215 && Memory::radioids.at(2)->name == "Bob", "largest DMR ID is accepted");
        const QByteArray encoded = Memory::radioids.at(0)->encode();
        CHECK(encoded.left(4).toHex() == "03100001" && encoded.mid(5, 6) == "N0CALL", "the radio gets the ID as BCD and the name at offset 5");
        for(int i = 3; i < 5; i++)
            CHECK(Memory::radioids.at(i)->dmr_id == 0 && Memory::radioids.at(i)->name.isEmpty(), QString("left over slot %1 is cleared").arg(i + 1));
    }
    {   // boundaries that are accepted: DMR ID 1, a name of exactly 26 bytes (also as 13 two-byte letters)
        CsvList csv;
        CHECK(loadCsv(csv, CsvList::RadioIdList, "No.,Radio ID,Name\n1,1," + QString(26, 'a') + "\n2,2," + QString(13, QChar(0xe9)) + "\n"), "boundary values import");
        CHECK(Memory::radioids.at(0)->name.toUtf8().size() == 26 && Memory::radioids.at(1)->name.toUtf8().size() == 26, "names of 26 bytes are kept");
    }
    seedRadioIds();
    expectRejected(CsvList::RadioIdList, digestRadioIds, {
        {"radio id 0",              "No.,Radio ID,Name\n1,0,N0CALL\n",        "Radio ID must be 1..16777215"},
        {"radio id 16777216",       "No.,Radio ID,Name\n1,16777216,N0CALL\n", "Radio ID must be 1..16777215"},
        {"radio id not a number",   "No.,Radio ID,Name\n1,abc,N0CALL\n",      "Radio ID must be 1..16777215"},
        {"negative radio id",       "No.,Radio ID,Name\n1,-5,N0CALL\n",       "Radio ID must be 1..16777215"},
        {"empty name",              "No.,Radio ID,Name\n1,3100001,\n",        "Name must be 1..26 bytes"},
        {"name of 27 bytes",        "No.,Radio ID,Name\n1,3100001," + QString(27, 'a') + "\n", "Name must be 1..26 bytes"},
        {"name of 14 two-byte letters", "No.,Radio ID,Name\n1,3100001," + QString(14, QChar(0xe9)) + "\n", "Name must be 1..26 bytes"},
        {"duplicate name",          "No.,Radio ID,Name\n1,3100001,N0CALL\n2,3100002,N0CALL\n", "name 'N0CALL' is used twice"},
        {"more rows than slots",    "No.,Radio ID,Name\n" + rows(251, [](int i){ return QString("%1,%2,Id %1").arg(i + 1).arg(3100001 + i); }),
                                    "251 radio ids, the codeplug holds at most 250"},
    });
    {   // the largest list fits
        CsvList csv;
        CHECK(loadCsv(csv, CsvList::RadioIdList, "No.,Radio ID,Name\n" + rows(250, [](int i){ return QString("%1,%2,Id %1").arg(i + 1).arg(3100001 + i); })), "250 radio ids import");
        CHECK(Memory::radioids.at(249)->dmr_id == 3100250, "slot 250 is filled");
    }
}

// --- receive groups --------------------------------------------------------------------------------------------
static void seedTalkgroups(){
    for(int i = 0; i < 70; i++){
        Talkgroup *t = Memory::talkgroups.at(i);
        t->name = QString("TG%1").arg(i);
        t->dmr_id = 1000 + i;
        t->call_type = 1;   // Group Call
    }
    Talkgroup *p = Memory::talkgroups.at(70);
    p->name = "Bob";
    p->dmr_id = 2000;
    p->call_type = 0;       // Private Call
}
static QString digestReceiveGroups(){
    QStringList parts;
    for(ReceiveGroup *g : Memory::receive_group_call_lists){
        QStringList idxs;
        for(uint16_t i : g->tg_idxs) idxs << QString::number(i);
        parts << QString("%1:%2:%3:%4").arg(g->id).arg(g->name, idxs.join("+")).arg(g->talkgroups.size());
    }
    return parts.join(",");
}
static QString members(int count){
    QStringList names;
    for(int i = 0; i < count; i++) names << QString("TG%1").arg(i);
    return names.join("|");
}
static void seedReceiveGroups(){
    for(int i = 0; i < 5; i++){
        ReceiveGroup *g = Memory::receive_group_call_lists.at(i);
        g->name = QString("Stale %1").arg(i);
        g->tg_idxs = {3};
        g->talkgroups = {Memory::talkgroups.at(3)};
    }
}
static void caseReceiveGroupsWired(){
    // ReceiveGroupCallList must reach the receive group parser and leave the talk group list alone
    freshMemory();
    seedTalkgroups();
    CsvList csv;
    CHECK(loadCsv(csv, CsvList::ReceiveGroupCallList, "No.,Group Name,Members\n1,Local,TG1|1000\n2,Wide,TG2|TG3\n"), "receive group import succeeds");
    CHECK(Memory::receive_group_call_lists.at(0)->name == "Local", "slot 1 holds the first group");
    CHECK(Memory::receive_group_call_lists.at(1)->name == "Wide", "slot 2 holds the second group");
    for(int i = 0; i < 70; i++)
        CHECK(Memory::talkgroups.at(i)->name == QString("TG%1").arg(i) && Memory::talkgroups.at(i)->dmr_id == uint32_t(1000 + i), QString("talk group %1 is not overwritten").arg(i));
}
static void caseReceiveGroups(){
    freshMemory();
    seedTalkgroups();
    seedReceiveGroups();
    {
        CsvList csv;
        // by name, by DMR ID of a group call, repeated members once; the No. column is not used
        CHECK(loadCsv(csv, CsvList::ReceiveGroupCallList, "No.,Group Name,Members\n99,Local,TG1|1000| TG1 |1002\n7,Wide,TG2|TG3\n"), "receive group import succeeds");
        CHECK(csv.errors.isEmpty(), "no errors: " + csv.errors.join("|"));
        ReceiveGroup *local = Memory::receive_group_call_lists.at(0);
        CHECK(local->name == "Local" && local->tg_idxs == QVector<uint16_t>({1, 0, 2}), "members by name and by DMR ID, in the given order");
        CHECK(local->talkgroups.size() == 3 && local->talkgroups.at(0) == Memory::talkgroups.at(1), "members are linked after load()");
        CHECK(Memory::receive_group_call_lists.at(1)->name == "Wide", "second row in slot 2");
        for(int i = 2; i < 5; i++){
            ReceiveGroup *g = Memory::receive_group_call_lists.at(i);
            CHECK(g->name.isEmpty() && g->tg_idxs.isEmpty() && g->talkgroups.empty(), QString("left over slot %1 is cleared").arg(i + 1));
        }
    }
    {   // the stock CPS columns: names in "Contact"
        CsvList csv;
        CHECK(loadCsv(csv, CsvList::ReceiveGroupCallList, "No.,Group Name,Contact,Contact TG/DMR ID\n1,Stock,TG5|TG6,1005|1006\n"), "stock layout imports");
        CHECK(Memory::receive_group_call_lists.at(0)->tg_idxs == QVector<uint16_t>({5, 6}), "members read from the Contact column");
    }
    {   // boundaries that are accepted: 64 members, a name of 32 bytes
        CsvList csv;
        CHECK(loadCsv(csv, CsvList::ReceiveGroupCallList, "No.,Group Name,Members\n1," + QString(32, 'g') + "," + members(64) + "\n"), "64 members and a 32 byte name import");
        CHECK(Memory::receive_group_call_lists.at(0)->tg_idxs.size() == 64, "all 64 members are kept");
    }
    seedReceiveGroups();
    expectRejected(CsvList::ReceiveGroupCallList, digestReceiveGroups, {
        {"unknown member",          "No.,Group Name,Members\n1,Local,TG1|Nobody\n",   "no talkgroup named or numbered 'Nobody'"},
        {"unknown DMR ID",          "No.,Group Name,Members\n1,Local,TG1|424242\n",   "no talkgroup named or numbered '424242'"},
        {"private call DMR ID",     "No.,Group Name,Members\n1,Local,TG1|2000\n",     "no talkgroup named or numbered '2000'"},
        {"no members",              "No.,Group Name,Members\n1,Local,\n",             "has no members"},
        {"empty name",              "No.,Group Name,Members\n1,,TG1\n",               "Name must be 1..32 bytes"},
        {"name of 33 bytes",        "No.,Group Name,Members\n1," + QString(33, 'g') + ",TG1\n", "Name must be 1..32 bytes"},
        {"duplicate name",          "No.,Group Name,Members\n1,Local,TG1\n2,Local,TG2\n", "name 'Local' is used twice"},
        {"65 members",              "No.,Group Name,Members\n1,Local," + members(65) + "\n", "has more than 64 members"},
        {"more rows than slots",    "No.,Group Name,Members\n" + rows(101, [](int i){ return QString("%1,Group %1,TG1").arg(i + 1); }),
                                    "101 receive groups, the codeplug holds at most 100"},
    });
}

// --- roaming channels ------------------------------------------------------------------------------------------
static QString digestRoamingChannels(){
    QStringList parts;
    for(RoamingChannel *c : Memory::roaming_channels)
        parts << QString("%1:%2:%3:%4:%5:%6").arg(c->id).arg(c->name).arg(c->rx_frequency).arg(c->tx_frequency).arg(c->color_code).arg(c->slot);
    return parts.join(",");
}
static void seedRoamingChannels(){
    for(int i = 0; i < 5; i++){
        RoamingChannel *c = Memory::roaming_channels.at(i);
        c->name = QString("Stale %1").arg(i); c->rx_frequency = 44000000 + i; c->tx_frequency = 44500000 + i; c->color_code = 5; c->slot = 1;
    }
}
static void caseRoamingChannels(){
    freshMemory();
    seedRoamingChannels();
    {
        CsvList csv;
        CHECK(loadCsv(csv, CsvList::RoamingChannel,
            "Name,Receive Frequency,Transmit Frequency,Color Code,Slot\n"
            "RC One,444.50000,449.50000,1,1\n"
            "RC Two,443.25000,448.25000,14,2\n"
            "RC Zero,430.00000,435.00000,0,1\n"), "roaming channel import succeeds");
        CHECK(csv.errors.isEmpty(), "no errors: " + csv.errors.join("|"));
        RoamingChannel *one = Memory::roaming_channels.at(0);
        CHECK(one->name == "RC One" && one->rx_frequency == 44450000 && one->tx_frequency == 44950000 && one->color_code == 1 && one->slot == 0, "first row in slot 1");
        CHECK(one->getRxFrequencyString() == "444.50000" && one->encode().left(8).toHex() == "4445000044950000", "frequencies reach the encoder as BCD in 10 Hz units");
        RoamingChannel *two = Memory::roaming_channels.at(1);
        CHECK(two->name == "RC Two" && two->rx_frequency == 44325000 && two->tx_frequency == 44825000 && two->color_code == 14 && two->slot == 1, "second row in slot 2");
        CHECK(Memory::roaming_channels.at(2)->color_code == 0, "color code 0 is accepted");
        for(int i = 3; i < 5; i++){
            RoamingChannel *c = Memory::roaming_channels.at(i);
            CHECK(c->name.isEmpty() && c->rx_frequency == 0 && c->tx_frequency == 0 && c->color_code == 0 && c->slot == 0, QString("left over slot %1 is cleared").arg(i + 1));
        }
    }
    {   // the No. column of the stock export is not used, and the largest frequency the radio can store is accepted
        CsvList csv;
        CHECK(loadCsv(csv, CsvList::RoamingChannel, "No.,Name,Receive Frequency,Transmit Frequency,Color Code,Slot\n9,Top,999.99999,0.00001,1,2\n"), "frequency limits import");
        CHECK(Memory::roaming_channels.at(0)->rx_frequency == 99999999 && Memory::roaming_channels.at(0)->tx_frequency == 1, "frequencies are stored in 10 Hz units");
    }
    seedRoamingChannels();
    const QString head = "Name,Receive Frequency,Transmit Frequency,Color Code,Slot\n";
    expectRejected(CsvList::RoamingChannel, digestRoamingChannels, {
        {"empty name",              head + ",444.5,449.5,1,1\n",                          "Name must be 1..16 bytes"},
        {"name of 17 bytes",        head + QString(17, 'r') + ",444.5,449.5,1,1\n",       "Name must be 1..16 bytes"},
        {"duplicate name",          head + "RC,444.5,449.5,1,1\nRC,443.5,448.5,1,1\n",    "name 'RC' is used twice"},
        {"frequency 0",             head + "RC,0,449.5,1,1\n",                            "Frequency must be in MHz, above 0 and below 1000"},
        {"frequency not a number",  head + "RC,abc,449.5,1,1\n",                          "Frequency must be in MHz, above 0 and below 1000"},
        {"frequency nan",           head + "RC,nan,449.5,1,1\n",                          "Frequency must be in MHz, above 0 and below 1000"},
        {"frequency inf",           head + "RC,444.5,inf,1,1\n",                          "Frequency must be in MHz, above 0 and below 1000"},
        {"frequency of 1000 MHz",   head + "RC,1000,449.5,1,1\n",                         "Frequency must be in MHz, above 0 and below 1000"},
        {"frequency of 10 THz",     head + "RC,444.5,10000000,1,1\n",                     "Frequency must be in MHz, above 0 and below 1000"},
        {"frequency rounding up to 1000 MHz", head + "RC,999.999996,449.5,1,1\n",         "Frequency must be in MHz, above 0 and below 1000"},
        {"color code 15",           head + "RC,444.5,449.5,15,1\n",                       "Color Code must be 0..14"},
        {"negative color code",     head + "RC,444.5,449.5,-1,1\n",                       "Color Code must be 0..14"},
        {"color code not a number", head + "RC,444.5,449.5,x,1\n",                        "Color Code must be 0..14"},
        {"slot 0",                  head + "RC,444.5,449.5,1,0\n",                        "Slot must be 1 or 2"},
        {"slot 3",                  head + "RC,444.5,449.5,1,3\n",                        "Slot must be 1 or 2"},
        {"slot empty",              head + "RC,444.5,449.5,1,\n",                         "Slot must be 1 or 2"},
        {"more rows than slots",    head + rows(251, [](int i){ return QString("RC %1,444.5,449.5,1,1").arg(i); }),
                                    "251 roaming channels, the codeplug holds at most 250"},
    });
}

// --- roaming zones ---------------------------------------------------------------------------------------------
static QString digestRoamingZones(){
    QStringList parts;
    for(RoamingZone *z : Memory::roaming_zones){
        QStringList idxs;
        for(int i : z->channel_idxs) idxs << QString::number(i);
        parts << QString("%1:%2:%3:%4").arg(z->id).arg(z->name, idxs.join("+")).arg(z->channels.size());
    }
    return parts.join(",");
}
static void seedRoamingChannelNames(int count){
    for(int i = 0; i < count; i++){
        RoamingChannel *c = Memory::roaming_channels.at(i);
        c->name = QString("RC%1").arg(i);
        c->rx_frequency = 44000000 + i;
        c->tx_frequency = 44500000 + i;
    }
}
static QString roamingMembers(int count){
    QStringList names;
    for(int i = 0; i < count; i++) names << QString("RC%1").arg(i);
    return names.join("|");
}
static void seedRoamingZones(){
    for(int i = 0; i < 5; i++){
        RoamingZone *z = Memory::roaming_zones.at(i);
        z->name = QString("Stale %1").arg(i);
        z->channel_idxs = {3};
        z->channels = {Memory::roaming_channels.at(3)};
    }
}
static void caseRoamingZones(){
    freshMemory();
    seedRoamingChannelNames(70);
    seedRoamingZones();
    {
        CsvList csv;
        CHECK(loadCsv(csv, CsvList::RoamingZone, "Zone Name,Members\nEAST,RC1|RC0\nWEST,RC3|RC1\n"), "roaming zone import succeeds");
        CHECK(csv.errors.isEmpty(), "no errors: " + csv.errors.join("|"));
        RoamingZone *east = Memory::roaming_zones.at(0);
        CHECK(east->name == "EAST" && east->channel_idxs == QVector<int>({1, 0}), "members are found by name, in the given order");
        CHECK(east->channels.size() == 2 && east->channels.at(0) == Memory::roaming_channels.at(1), "members are linked after load()");
        CHECK(Memory::roaming_zones.at(1)->name == "WEST" && Memory::roaming_zones.at(1)->channel_idxs == QVector<int>({3, 1}), "second row in slot 2");
        for(int i = 2; i < 5; i++){
            RoamingZone *z = Memory::roaming_zones.at(i);
            CHECK(z->name.isEmpty() && z->channel_idxs.isEmpty() && z->channels.isEmpty(), QString("left over slot %1 is cleared").arg(i + 1));
        }
    }
    {   // the stock column names, a No. column that is not used, 64 members and a name of 16 bytes
        CsvList csv;
        CHECK(loadCsv(csv, CsvList::RoamingZone, "No.,Name,Roaming Channel Member\n40," + QString(16, 'z') + "," + roamingMembers(64) + "\n"), "64 members import");
        CHECK(Memory::roaming_zones.at(0)->channel_idxs.size() == 64, "all 64 members are kept");
    }
    seedRoamingZones();
    expectRejected(CsvList::RoamingZone, digestRoamingZones, {
        {"unknown member",          "Zone Name,Members\nEAST,RC1|Ghost\n",         "no roaming channel named 'Ghost'"},
        {"no members",              "Zone Name,Members\nEAST,\n",                  "has no members"},
        {"empty name",              "Zone Name,Members\n,RC1\n",                   "Name must be 1..16 bytes"},
        {"name of 17 bytes",        "Zone Name,Members\n" + QString(17, 'z') + ",RC1\n", "Name must be 1..16 bytes"},
        {"duplicate name",          "Zone Name,Members\nEAST,RC1\nEAST,RC2\n",     "name 'EAST' is used twice"},
        {"65 members",              "Zone Name,Members\nEAST," + roamingMembers(65) + "\n", "has more than 64 members"},
        {"more rows than slots",    "Zone Name,Members\n" + rows(65, [](int i){ return QString("Z%1,RC1").arg(i); }),
                                    "65 roaming zones, the codeplug holds at most 64"},
    });
}

// ---------------------------------------------------------------------------------------------------------------
// Digital contacts
// ---------------------------------------------------------------------------------------------------------------
static void caseContactsHeaderless(){
    // database exports without a header line: No, DMR ID, ?, Callsign, Name, City, ?, Region, Country
    freshMemory();
    Memory::initDigitalContacts();
    CsvList csv;
    CHECK(loadCsv(csv, CsvList::DigitalContactList,
        "1,3100001,x,N0CALL,Bob,Springfield,y,Ohio,USA\n"
        "2,3100002,x,K2ABC,Ann,Shelbyville,y,Ohio,USA\n"), "header-less database imports");
    CHECK(csv.errors.isEmpty(), "no errors: " + csv.errors.join("|"));
    DigitalContact *first = Memory::digital_contacts.at(0);
    CHECK(first->radio_id == 3100001 && first->callsign == "N0CALL" && first->name == "Bob" && first->city == "Springfield"
          && first->state == "Ohio" && first->country == "USA", "first row is in slot 1 with every column");
    CHECK(Memory::digital_contacts.at(1)->callsign == "K2ABC", "second row is in slot 2");
}

static void caseContactsWithoutNumber(){
    freshMemory();
    Memory::initDigitalContacts();
    CsvList csv;
    CHECK(loadCsv(csv, CsvList::DigitalContactList,
        "Radio ID,Callsign,Name,City,State,Country,Remarks,Call Type,Call Alert\n"
        "3100001,N0CALL,Bob,Springfield,Ohio,USA,,Private Call,None\n"
        "3100002,K2ABC,Ann,Shelbyville,Ohio,USA,,Group Call,None\n"), "contacts without a No. column import");
    CHECK(csv.errors.isEmpty(), "no errors: " + csv.errors.join("|"));
    CHECK(Memory::digital_contacts.at(0)->callsign == "N0CALL" && Memory::digital_contacts.at(1)->callsign == "K2ABC", "rows fill the slots in file order");
    CHECK(Memory::digital_contacts.at(1)->call_type == 1, "the other columns are read");
}

static void caseContactsOutsideDatabase(){
    freshMemory();
    Memory::initDigitalContacts();
    const int size = Memory::digital_contacts.size();
    CsvList csv;
    const bool ok = loadCsv(csv, CsvList::DigitalContactList,
        "No.,Radio ID,Callsign,Name,City,State,Country,Remarks,Call Type,Call Alert\n"
        "1,3100001,N0CALL,Bob,,,,,Private Call,None\n"
        "0,3100002,K2ABC,Ann,,,,,Private Call,None\n"
        + QString("%1,3100003,W2ABC,Cy,,,,,Private Call,None\n").arg(size + 1)
        + QString("%1,3100004,N0CALL,Di,,,,,Private Call,None\n").arg(size));
    CHECK(!ok, "rows outside the contact database fail load()");
    // one message for the whole file, not one per row
    CHECK(csv.errors.size() == 1, "one error for all rows: " + csv.errors.join("|"));
    CHECK(csv.errors.size() == 1 && csv.errors.first().contains("2 of 4 contact rows have a No. outside 1.." + QString::number(size))
          && csv.errors.first().contains("first: row 2, No. '0'"), "the error counts the rows and names the first: " + csv.errors.join("|"));
    CHECK(anyContains(g_critical, "contact rows have a No. outside"), "the error is logged with qCritical");
    CHECK(Memory::digital_contacts.at(0)->callsign == "N0CALL" && Memory::digital_contacts.at(size - 1)->callsign == "N0CALL", "the rows inside the database are imported");
}

static void caseLoadFailureLinks(){
    // A file that fails stops load(), but the files before it keep their references.
    freshMemory();
    Memory::initDigitalContacts();
    CsvList csv;
    const bool ok = csv.load(QMap<CsvList::ListType, QString>{
        {CsvList::Channel, writeFile("No.,Channel Name,Receive Frequency,Transmit Frequency\n1,Ch0,446.00000,446.00000\n2,Ch1,446.01250,446.01250\n")},
        {CsvList::Zone, writeFile("No.,Zone Name,Zone Hide,Zone Channel Member,Zone Channel Member RX Frequency,Zone Channel Member TX Frequency\n"
                                  "1,Local,0,Ch0|Ch1,446.00000|446.01250,446.00000|446.01250\n")},
        {CsvList::DigitalContactList, writeFile("No.,Radio ID,Callsign,Name\n0,3100001,N0CALL,Bob\n")},
    });
    CHECK(!ok, "load() fails");
    CHECK(Memory::zones.at(0)->channels.size() == 2, "the zone imported before the failing file is linked to its channels");
}

// ---------------------------------------------------------------------------------------------------------------
// Quick Text (prefabricated SMS)
// ---------------------------------------------------------------------------------------------------------------
class MemDevice : public Device {
public:
    QByteArray image = QByteArray(0x2600000, char(0xff));
    QByteArray readMemoryAddress(int a, int l) override { return image.mid(a, l); }
    void writeMemoryAddress(int a, QByteArray d) override { image.replace(a, d.size(), d); }
    // what Device::writeOtherData() does with the collected blocks
    void flush(){
        for(const auto &[addr, data] : write_data) writeMemory(addr, data);
        write_data.clear();
    }
};
constexpr int kBytemap = 0x1640800, kList = 0x1640000, kBodies = 0x2140000, kBankStride = 0x40000, kBank = 0x800, kBody = 0x100;

static void setMessages(const QStringList &texts, int first_slot = 0, int step = 1){
    for(PrefabricatedSms *s : Memory::prefabricated_sms_list) s->text.clear();
    for(int i = 0; i < texts.size(); i++) Memory::prefabricated_sms_list.at(first_slot + i * step)->text = texts.at(i);
}
static QStringList numbered(int count){
    QStringList texts;
    for(int i = 0; i < count; i++) texts << QString("Message %1").arg(i);
    return texts;
}
static QByteArray expectedBytemap(int count){
    QByteArray b(0x90, 0);
    for(int i = 0; i < 100; i++) b[i] = char(i < count ? 0x00 : 0xff);
    return b;
}
static QByteArray expectedList(int count){
    QByteArray b(100 * 0x10, 0);
    for(int i = 0; i < count; i++){
        b[i * 0x10 + 2] = char(i + 1 < count ? i + 1 : 0xff);
        b[i * 0x10 + 3] = char(i);
    }
    return b;
}
static QByteArray body(const QByteArray &text){
    return text.leftJustified(kBody, '\0', true);
}

static void caseQuickTextLayout(){
    for(int count : {1, 3, 8, 9, 16, 17, 100}){
        freshMemory();
        MemDevice dev;
        // the messages sit in scattered slots; the radio gets them packed from index 0, in slot order
        QStringList texts = numbered(count);
        setMessages(texts, 0, 100 / count);
        dev.writePrefabSms();
        dev.flush();
        const QString what = QString("%1 messages: ").arg(count);
        CHECK(dev.image.mid(kBytemap, 0x90) == expectedBytemap(count), what + "bytemap");
        CHECK(dev.image.mid(kList, 100 * 0x10) == expectedList(count), what + "linked list");
        bool bodies_ok = true;
        for(int i = 0; i < count; i++)
            bodies_ok = bodies_ok && dev.image.mid(kBodies + (i / 8) * kBankStride + (i % 8) * kBody, kBody) == body(texts.at(i).toUtf8());
        CHECK(bodies_ok, what + "message bodies, 8 per bank, one bank every 0x40000");
        const int banks = (count + 7) / 8;
        bool rest_untouched = true;
        for(int bank = 0; bank < 13; bank++){
            const QByteArray tail = dev.image.mid(kBodies + bank * kBankStride + (bank < banks ? kBank : 0), 0x40000 - (bank < banks ? kBank : 0));
            rest_untouched = rest_untouched && tail == QByteArray(tail.size(), char(0xff));
        }
        CHECK(rest_untouched, what + "nothing is written outside the banks in use");
    }
}

static void caseQuickTextText(){
    freshMemory();
    MemDevice dev;
    const QString longText = QString(120, 'x');
    setMessages({longText, "Short", "With zero padding"});
    dev.writePrefabSms();
    dev.flush();
    CHECK(dev.image.mid(kBodies, kBody) == body(QByteArray(99, 'x')), "a message is cut at 99 characters and zero padded");
    CHECK(dev.image.at(kBodies + 99) == 0, "the byte after the 99th character is zero");
    CHECK(dev.image.mid(kBodies + kBody, kBody) == body("Short"), "a short message is zero padded to 0x100 bytes");
}

static void caseQuickTextRoundTrip(){
    freshMemory();
    MemDevice dev;
    QStringList texts = numbered(21);
    texts[4] = "need help, come now";
    setMessages(texts, 0, 4);   // slots 0, 4, 8, ... 80
    dev.writePrefabSms();
    dev.flush();

    freshMemory();
    dev.readPrefabricatedSms();
    for(int i = 0; i < 21; i++)
        CHECK(Memory::prefabricated_sms_list.at(i)->text == texts.at(i), QString("message %1 reads back").arg(i));
    for(int i = 21; i < 100; i++)
        CHECK(Memory::prefabricated_sms_list.at(i)->text.isEmpty(), QString("slot %1 stays empty").arg(i));
}

static void caseQuickTextOnlyD878(){
    // the layout is known for the D878UVII FW 4.00 only
    for(RadioModel model : {RadioModel::D890UV_FW103, RadioModel::D168UV, RadioModel::None}){
        freshMemory();
        Memory::radio_model = model;
        MemDevice dev;
        setMessages(numbered(3));
        dev.writePrefabSms();
        CHECK(dev.write_data.empty(), QString("nothing is written for radio model %1").arg(int(model)));
    }
    // no messages in memory: the radio keeps its own
    freshMemory();
    MemDevice dev;
    setMessages({});
    dev.writePrefabSms();
    CHECK(dev.write_data.empty(), "nothing is written when there are no messages");
}

static void caseQuickTextReadPadding(){
    // The bytemap is 0x90 bytes: 100 flags, then zero padding that must not read as 44 more messages.
    freshMemory();
    for(int i = 0; i < 44; i++) Memory::prefabricated_sms_list.push_back(new PrefabricatedSms());
    MemDevice dev;
    QByteArray bytemap(0x90, 0);
    for(int i = 0; i < 100; i++) bytemap[i] = char(i == 0 ? 0x00 : 0xff);
    dev.image.replace(kBytemap, bytemap.size(), bytemap);
    dev.image.replace(kBodies, kBody, body("only message"));
    dev.readPrefabricatedSms();
    CHECK(Memory::prefabricated_sms_list.at(0)->text == "only message", "message 0 is read");
    int stray = 0;
    for(int i = 1; i < Memory::prefabricated_sms_list.size(); i++) if(!Memory::prefabricated_sms_list.at(i)->text.isEmpty()) stray++;
    CHECK(stray == 0, QString("%1 entries were read from the zero padding of the bytemap").arg(stray));
}

// ---------------------------------------------------------------------------------------------------------------
struct TestCase { const char *name; void (*run)(); };
static const TestCase kCases[] = {
    {"ptt-prohibit",             casePttProhibit},
    {"channel-optional-columns", caseChannelOptionalColumns},
    {"zone-channel-selection",   caseZoneChannelSelection},
    {"radio-ids",                caseRadioIds},
    {"receive-groups-wired",     caseReceiveGroupsWired},
    {"receive-groups",           caseReceiveGroups},
    {"roaming-channels",         caseRoamingChannels},
    {"roaming-zones",            caseRoamingZones},
    {"contacts-headerless",      caseContactsHeaderless},
    {"contacts-without-number",  caseContactsWithoutNumber},
    {"contacts-outside",         caseContactsOutsideDatabase},
    {"load-failure-links",       caseLoadFailureLinks},
    {"quick-text-layout",        caseQuickTextLayout},
    {"quick-text-text",          caseQuickTextText},
    {"quick-text-round-trip",    caseQuickTextRoundTrip},
    {"quick-text-d878-only",     caseQuickTextOnlyD878},
    {"quick-text-read-padding",  caseQuickTextReadPadding},
};

int main(int argc, char **argv){
    QCoreApplication app(argc, argv);
    qInstallMessageHandler(captureMessages);
    QTemporaryDir dir;
    g_dir = &dir;

    QStringList wanted;
    for(int i = 1; i < argc; i++) wanted << argv[i];
    if(wanted == QStringList{"list"}){
        for(const TestCase &c : kCases) printf("%s\n", c.name);
        return 0;
    }
    for(const QString &name : wanted){
        bool known = false;
        for(const TestCase &c : kCases) known = known || name == c.name;
        if(!known){ fprintf(stderr, "unknown case '%s' (csv-import-test list)\n", qPrintable(name)); return 2; }
    }

    for(const TestCase &c : kCases){
        if(!wanted.isEmpty() && !wanted.contains(c.name)) continue;
        const int failed_before = g_failures, checks_before = g_checks;
        c.run();
        printf("%-26s %s (%d checks)\n", c.name, g_failures == failed_before ? "ok" : "FAILED", g_checks - checks_before);
        fflush(stdout);
    }
    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
