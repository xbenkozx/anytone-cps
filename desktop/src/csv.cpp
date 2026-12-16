#include "csv.h"

#include <QFile>
#include <QDebug>
#include <QTextStream>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include "constants.h"
#include "memory/anytone_memory.h"
#include "memory/aes_encryption_code.h"
#include "memory/channel.h"
#include "memory/digital_contact.h"
#include "memory/radioid.h"
#include "memory/aprs_settings.h"
#include "memory/optional_settings.h"
#include "memory/talkgroup.h"
#include "memory/auto_repeater_offset_frequency.h"
#include "memory/dtmf_settings.h"
#include "memory/analog_address.h"
#include "memory/fm.h"
#include "memory/gps_roaming.h"
#include "memory/roaming_channel.h"
#include "memory/roaming_zone.h"
#include "memory/prefabricated_sms.h"
#include "memory/receive_group_call_list.h"

QMap<CsvList::ListType, QString> CsvList::loadFile(QString filepath){
    QFile file(filepath);
    if (!file.open(QIODevice::ReadOnly)) {
        qDebug() << "ERR: Cannot open file";
        return QMap<ListType, QString>();
    }

    QFileInfo fileInfo(file.fileName());

    QTextStream tstream(&file);

    QMap<ListType, QString> list;
    while (!tstream.atEnd())
    {
        QString line = tstream.readLine();
        if(line.startsWith("#")) continue;
        QStringList str_s = line.split(",");
        if(str_s.size() < 2) continue;
        ListType id = static_cast<ListType>(str_s.at(0).toInt());
        QString fpath = fileInfo.absolutePath() + "/" + str_s.at(1);
        fpath.remove("\"");
        list.insert(id, fpath);
    }

    file.close();

    return list;
}
bool CsvList::load(QMap<ListType, QString> mlist){
    if(mlist.size() > 0) list = mlist;

    bool ok = true;
    int i = 0;
    for (auto [key, value] : list.asKeyValueRange()) {
        emit update1(i, list.size(), "Importing");
        emit update2(0, 0, "");
        // qDebug() << value << key;
        if(!loadCsvFile(value, key)){ ok = false; break; }
        if(!errors.isEmpty()){
            for(const QString &e : errors) qCritical().noquote() << value + ":" << e;
            ok = false;
            break;
        }
        i++;
    }

    // Also after a failure: the files imported before it stay in memory and must point at each other.
    Anytone::Memory::linkReferences();

    return ok;
}
bool CsvList::save(QString filepath){
    return true;
}
void CsvList::run(){
    load();
    emit finished(0);
}

bool CsvList::loadCsvFile(QString filepath, CsvList::ListType list_type){
    QFile file(filepath);
    if (!file.open(QIODevice::ReadOnly)) {
        qDebug() << "ERR: Cannot open file";
        return false;
    }

    data_list.clear();
    headers.clear();
    errors.clear();

    emit update2(0, 0, "Loading CSV File");

    static const QRegularExpression csvComma(
        R"(,(?=(?:[^"]*"[^"]*")*[^"]*$))"
    );

    QString data = file.readAll();

    int item_count = data.split('\n').size();

    QTextStream tstream(&data, QIODevice::ReadOnly);

    // --- Read and process headers ---
    QString header_str = tstream.readLine();
    if (header_str.startsWith(QChar(0xFEFF)))
        header_str.remove(0, 1);
    if (header_str.endsWith(','))
        header_str.chop(1);

    // Tab-separated exports (e.g. przemienniki.net repeater lists)
    const bool tab_separated = header_str.contains('\t');
    auto splitLine = [&](const QString &line) -> QStringList {
        return tab_separated ? line.split('\t') : line.split(csvComma);
    };

    QStringList headers = splitLine(header_str);

    // Strip quotes from headers once; trim stray whitespace
    // (e.g. the official zone export has a trailing space in "Zone Hide ")
    for (QString &h : headers) {
        if (h.size() >= 2 && h.front() == '"' && h.back() == '"')
            h = h.mid(1, h.size() - 2);
        h = h.trimmed();
    }

    // Header-less contact databases (e.g. DMR user DB exports such as
    // contacts_Europe_*.csv) start directly with data: first field numeric.
    // Synthesize column names by position and treat the line as data.
    QString first_data_line;
    bool first_field_numeric = false;
    if (!headers.isEmpty()) headers.first().toInt(&first_field_numeric);
    if (list_type == ListType::DigitalContactList && first_field_numeric) {
        first_data_line = header_str;
        if (headers.size() == 9) {
            // No, DMR ID, ?, Callsign, Name, City, ?, Region, Country
            headers = QStringList{"No.", "Radio ID", "Unused1", "Callsign",
                                  "Name", "City", "Unused2", "State", "Country"};
        } else {
            headers = QStringList{"No.", "Radio ID", "Callsign", "Name", "City",
                                  "State", "Country", "Remarks", "Call Type", "Call Alert"};
        }
    }

    // --- Parse rows ---
    int index = 0;
    int skipped = 0;
    auto parseLine = [&](const QString &line){
        if(item_count > 100 && index % int(item_count/100) == 0) update2(index, item_count, "Loading CSV File");
        QStringList fields = splitLine(line);
        if (fields.size() < headers.size()) {
            skipped++;
            return;
        }

        QHash<QString, QString> row;
        row.reserve(headers.size());

        for (int i = 0; i < headers.size(); ++i) {
            QString v = fields.at(i);
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"')
                v = v.mid(1, v.size() - 2);

            row.insert(headers.at(i), std::move(v));
        }

        data_list.append(std::move(row));
        index++;
    };

    if (!first_data_line.isEmpty()) parseLine(first_data_line);
    while (!tstream.atEnd()) parseLine(tstream.readLine());

    qDebug().nospace() << "CSV: " << data_list.size() << " rows parsed, " << skipped
                       << " skipped (header has " << headers.size() << " columns: "
                       << headers.join("|") << ")";

    file.close();

    parseData(list_type);   

    return true;
}
bool CsvList::saveCsvFile(QString filepath, CsvList::ListType list_type){
    return true;
}

void CsvList::parseData(CsvList::ListType list_type){
    switch(list_type){
        case CsvList::ListType::Channel:
            // Repeater directory export (przemienniki.net): no channel
            // numbers, identified by its Callsign/Duplex columns.
            if(!data_list.isEmpty() && data_list.first().contains("Callsign")
                                    && data_list.first().contains("Duplex")){
                parseRepeaterListData();
            }else{
                parseChannelData();
            }
            break;
        case CsvList::ListType::DigitalContactList:
            parseDigitalContactData();
            break;
        case CsvList::ListType::RadioIdList:
            parseRadioIdData();
            break;
        case CsvList::ListType::TalkGroups:
            parseTalkgroupData();
            break;
        case CsvList::ListType::Zone:
            parseZoneData();
            break;
        case CsvList::ListType::ScanList:
            parseTalkgroupData();
            break;
        case CsvList::ListType::AnalogAddressBook:
            parseTalkgroupData();
            break;
        case CsvList::ListType::FM:
            parseTalkgroupData();
            break;
        case CsvList::ListType::ReceiveGroupCallList:
            parseReceiveGroupCallList();
            break;
        case CsvList::ListType::Tone5Encode:
            parseTalkgroupData();
            break;
        case CsvList::ListType::Tone2Encode:
            parseTalkgroupData();
            break;
        case CsvList::DTMFEncode:
            parseDTMFEncode();
            break;
        case CsvList::HotKey_QuickCall:
            parseHotKey_QuickCall();
            break;
        case CsvList::HotKey_State:
            parseHotKey_State();
            break;
        case CsvList::HotKey_HotKey:
            parseHotKey_HotKey();
            break;
        case CsvList::AutoRepeaterOffsetFrequencies:
            parseAutoRepeaterOffsetFrequencies();
            break;
        case CsvList::RoamingChannel:
            parseRoamingChannel();
            break;
        case CsvList::RoamingZone:
            parseRoamingZone();
            break;
        case CsvList::APRS:
            parseAPRS();
            break;
        case CsvList::GPSRoaming:
            parseGPSRoaming();
            break;
        case CsvList::OptionalSettings:
            parseOptionalSettings();
            break;
        case CsvList::AlertTone:
            parseAlertTone();
            break;
        case CsvList::AESEncryptionCode:
            parseAESEncryptionCode();
            break;
        default:
            break;
    }
}
void CsvList::parseAESEncryptionCode(){
    for(QHash<QString, QString> data : data_list){
        int idx = data["No."].toInt() - 1;
        Anytone::AesEncryptionCode *key = Anytone::Memory::aes_encryption_keys.at(idx);

    }
}
void CsvList::parseAlertTone(){
    Anytone::OptionalSettings *os = Anytone::Memory::optional_settings;
    QHash<QString, QString> data = data_list.at(0);
    os->call_permit_first_tone_freq = data["Freq11"].toInt();
    os->call_permit_first_tone_period = int(data["Time11"].toInt() / 10);
    os->call_permit_second_tone_freq = data["Freq12"].toInt();
    os->call_permit_second_tone_period = int(data["Time12"].toInt() / 10);
    os->call_permit_third_tone_freq = data["Freq13"].toInt();
    os->call_permit_third_tone_period = int(data["Time13"].toInt() / 10);
    os->call_permit_fourth_tone_freq = data["Freq14"].toInt();
    os->call_permit_fourth_tone_period = int(data["Time14"].toInt() / 10);
    os->call_permit_fifth_tone_freq = data["Freq15"].toInt();
    os->call_permit_fifth_tone_period = int(data["Time15"].toInt() / 10);

    os->idle_channel_first_tone_freq = data["Freq21"].toInt();
    os->idle_channel_first_tone_period = int(data["Time21"].toInt() / 10);
    os->idle_channel_second_tone_freq = data["Freq22"].toInt();
    os->idle_channel_second_tone_period = int(data["Time22"].toInt() / 10);
    os->idle_channel_third_tone_freq = data["Freq23"].toInt();
    os->idle_channel_third_tone_period = int(data["Time23"].toInt() / 10);
    os->idle_channel_fourth_tone_freq = data["Freq24"].toInt();
    os->idle_channel_fourth_tone_period = int(data["Time24"].toInt() / 10);
    os->idle_channel_fifth_tone_freq = data["Freq25"].toInt();
    os->idle_channel_fifth_tone_period = int(data["Time25"].toInt() / 10);

    os->call_reset_first_tone_freq = data["Freq31"].toInt();
    os->call_reset_first_tone_period = int(data["Time31"].toInt() / 10);
    os->call_reset_second_tone_freq = data["Freq32"].toInt();
    os->call_reset_second_tone_period = int(data["Time32"].toInt() / 10);
    os->call_reset_third_tone_freq = data["Freq33"].toInt();
    os->call_reset_third_tone_period = int(data["Time33"].toInt() / 10);
    os->call_reset_fourth_tone_freq = data["Freq34"].toInt();
    os->call_reset_fourth_tone_period = int(data["Time34"].toInt() / 10);
    os->call_reset_fifth_tone_freq = data["Freq35"].toInt();
    os->call_reset_fifth_tone_period = int(data["Time35"].toInt() / 10);

    os->call_end_first_tone_freq = data["Freq41"].toInt();
    os->call_end_first_tone_period = int(data["Time41"].toInt() / 10);
    os->call_end_second_tone_freq = data["Freq42"].toInt();
    os->call_end_second_tone_period = int(data["Time42"].toInt() / 10);
    os->call_end_third_tone_freq = data["Freq43"].toInt();
    os->call_end_third_tone_period = int(data["Time43"].toInt() / 10);
    os->call_end_fourth_tone_freq = data["Freq44"].toInt();
    os->call_end_fourth_tone_period = int(data["Time44"].toInt() / 10);
    os->call_end_fifth_tone_freq = data["Freq45"].toInt();
    os->call_end_fifth_tone_period = int(data["Time45"].toInt() / 10);

    os->call_all_first_tone_freq = data["Freq51"].toInt();
    os->call_all_first_tone_period = int(data["Time51"].toInt() / 10);
    os->call_all_second_tone_freq = data["Freq52"].toInt();
    os->call_all_second_tone_period = int(data["Time52"].toInt() / 10);
    os->call_all_third_tone_freq = data["Freq53"].toInt();
    os->call_all_third_tone_period = int(data["Time53"].toInt() / 10);
    os->call_all_fourth_tone_freq = data["Freq54"].toInt();
    os->call_all_fourth_tone_period = int(data["Time54"].toInt() / 10);
    os->call_all_fifth_tone_freq = data["Freq55"].toInt();
    os->call_all_fifth_tone_period = int(data["Time55"].toInt() / 10);
}
void CsvList::parseAnalogAddressBookData(){
    for(QHash<QString, QString> data : data_list){
        int idx = data["No."].toInt() - 1;
        Anytone::AnalogAddress *address = Anytone::Memory::analog_addresses.at(idx);
        address->number = data["Number"].toInt();
        address->name = data["Name"];
    }
}
void CsvList::parseAPRS(){
    Anytone::AprsSettings *aprs = Anytone::Memory::aprs_settings;
    QHash<QString, QString> data = data_list.at(0);

    aprs->manual_tx_interval = data["Manual TX Interval[s]"].toInt();
    aprs->auto_tx_interval = data["APRS Auto TX Interval[s]"].toInt();
    aprs->roaming_support = data["Support For Roaming"].toInt();
    aprs->fixed_location_beacon = data["Fixed Location Beacon"].toInt();
    aprs->repeater_activation_delay = data["Repeater Activation Delay[ms]"].toInt();
    aprs->tx_tone = data["APRS TX Tone"].toInt();
    aprs->to_call = data["TOCALL"];
    aprs->to_call_ssid = data["TOCALL SSID"].toInt();
    aprs->your_call = data["Your Call Sign"];
    aprs->your_call_ssid = data["Your SSID"].toInt();
    aprs->aprs_symbol = data["APRS Symbol Table"];
    aprs->map_icon = data["APRS Map Icon"];
    aprs->digipeater_path = data["Digipeater Path"];
    aprs->sending_text = data["Enter Your Sending Text"];
    

    if(data["Transmit Delay[ms]"].toInt() > 0){
        aprs->tx_delay = data["Transmit Delay[ms]"].toInt() / 20;
    }

    aprs->send_subtone = data["Send Sub Tone"].toInt();
    aprs->ctcss = data["CTCSS"].toInt();

    if(data["Prewave Time[ms]"].toInt() > 0){
        aprs->prewave_time = data["Prewave Time[ms]"].toInt() / 10;
    }

    aprs->tx_power = data["Transmit Power"].toInt();

    int idx = 1;
    for(Anytone::AprsReceiveFilter *rf : aprs->receive_filters){
        rf->enabled = data["Receive Filter" + QString::number(idx)].toInt();
        rf->callsign = data["Call Sign" + QString::number(idx)];
        rf->ssid = data["SSID" + QString::number(idx)].toInt();
        idx++;
    }

    aprs->filter_position = data["POSITION"].toInt();
    aprs->filter_mic_e = data["MIC-E"].toInt();
    aprs->filter_object = data["OBJECT"].toInt();
    aprs->filter_item = data["ITEM"].toInt();
    aprs->filter_message = data["MESSAGE"].toInt();
    aprs->filter_wx_report = data["WX REPORT"].toInt();
    aprs->filter_nmea_report = data["NMEA REPORT"].toInt();
    aprs->filter_status_report = data["STATUS REPORT"].toInt();
    aprs->filter_other = data["OTHER"].toInt();

    aprs->tx_freq_1 = qRound(data["Transmission Frequency0"].toDouble() * 100000);
    aprs->tx_freq_2 = qRound(data["Transmission Frequency1"].toDouble() * 100000);
    aprs->tx_freq_3 = qRound(data["Transmission Frequency2"].toDouble() * 100000);
    aprs->tx_freq_4 = qRound(data["Transmission Frequency3"].toDouble() * 100000);
    aprs->tx_freq_5 = qRound(data["Transmission Frequency4"].toDouble() * 100000);
    aprs->tx_freq_6 = qRound(data["Transmission Frequency5"].toDouble() * 100000);
    aprs->tx_freq_7 = qRound(data["Transmission Frequency6"].toDouble() * 100000);
    aprs->tx_freq_8 = qRound(data["Transmission Frequency7"].toDouble() * 100000);

    int fix1_lat_deg = data["LatiDegree"].toInt();
    int fix1_lat_min = data["LatiMinInt"].toInt();
    int fix1_lat_mark = data["LatiMinMark"].toInt();
    int fix1_lng_deg = data["LongtiDegree"].toInt();
    int fix1_lng_min = data["LongtiMinInt"].toInt();
    int fix1_lng_mark = data["LongtiMinMark"].toInt();
    
    aprs->fix_1_ns = data["North or South"].toInt();
    aprs->fix_1_ew = data["East or West Hemisphere"].toInt();



    aprs->fix_1_lat = Anytone::AprsSettings::degMinToDecimal(fix1_lat_deg, fix1_lat_min + qRound(double(fix1_lat_mark / 100)));
    aprs->fix_1_lng = Anytone::AprsSettings::degMinToDecimal(fix1_lng_deg, fix1_lng_min + qRound(double(fix1_lng_mark / 100)));

    aprs->digital_report_channel_1 = data["channel1"].toInt();
    aprs->digital_report_channel_2 = data["channel2"].toInt();
    aprs->digital_report_channel_3 = data["channel3"].toInt();
    aprs->digital_report_channel_4 = data["channel4"].toInt();
    aprs->digital_report_channel_5 = data["channel5"].toInt();
    aprs->digital_report_channel_6 = data["channel6"].toInt();
    aprs->digital_report_channel_7 = data["channel7"].toInt();
    aprs->digital_report_channel_8 = data["channel8"].toInt();

    aprs->digital_report_slot_1 = data["slot1"].toInt();
    aprs->digital_report_slot_2 = data["slot2"].toInt();
    aprs->digital_report_slot_3 = data["slot3"].toInt();
    aprs->digital_report_slot_4 = data["slot4"].toInt();
    aprs->digital_report_slot_5 = data["slot5"].toInt();
    aprs->digital_report_slot_6 = data["slot6"].toInt();
    aprs->digital_report_slot_7 = data["slot7"].toInt();
    aprs->digital_report_slot_8 = data["slot8"].toInt();

    aprs->digital_report_tg_1 = data["Aprs Tg1"].toInt();
    aprs->digital_report_tg_2 = data["Aprs Tg2"].toInt();
    aprs->digital_report_tg_3 = data["Aprs Tg3"].toInt();
    aprs->digital_report_tg_4 = data["Aprs Tg4"].toInt();
    aprs->digital_report_tg_5 = data["Aprs Tg5"].toInt();
    aprs->digital_report_tg_6 = data["Aprs Tg6"].toInt();
    aprs->digital_report_tg_7 = data["Aprs Tg7"].toInt();
    aprs->digital_report_tg_8 = data["Aprs Tg8"].toInt();

    aprs->digital_report_call_type_1 = data["Call Type1"].toInt();
    aprs->digital_report_call_type_2 = data["Call Type2"].toInt();
    aprs->digital_report_call_type_3 = data["Call Type3"].toInt();
    aprs->digital_report_call_type_4 = data["Call Type4"].toInt();
    aprs->digital_report_call_type_5 = data["Call Type5"].toInt();
    aprs->digital_report_call_type_6 = data["Call Type6"].toInt();
    aprs->digital_report_call_type_7 = data["Call Type7"].toInt();
    aprs->digital_report_call_type_8 = data["Call Type8"].toInt();


}
void CsvList::parseARC4EncryptionCode(){
    for(QHash<QString, QString> data : data_list){
        int idx = data["No."].toInt() - 1;
        Anytone::Arc4EncryptionCode *key = Anytone::Memory::arc4_encryption_keys.at(idx);

    }
}
void CsvList::parseAutoRepeaterOffsetFrequencies(){
    for(QHash<QString, QString> data : data_list){
        int idx = data["No."].toInt() - 1;
        Anytone::AutoRepeaterOffsetFrequency *arf = Anytone::Memory::ar_offset_frequencies.at(idx);
        arf->frequency = qRound(data["Offset Frequency"].toDouble() * 100000);
    }
}
// Index of value in names, ignoring case; -1 when absent.
static int indexOfNoCase(const QStringList &names, const QString &value){
    for(int i = 0; i < names.size(); i++)
        if(names.at(i).compare(value, Qt::CaseInsensitive) == 0) return i;
    return -1;
}
void CsvList::parseChannelData(){
    int row = 0;
    for(QHash<QString, QString> ch_data : data_list){
        int idx = ch_data["No."].toInt() - 1;
        row++;
        if(idx < 0 || idx >= Anytone::Memory::channels.size()){
            qDebug() << "WARN: Invalid channel index in CSV row" << row;
            continue;
        }
        Anytone::Channel *ch = Anytone::Memory::channels.at(idx);
        ch->name = ch_data["Channel Name"];
        ch->setFrequencyStr(ch_data["Receive Frequency"], ch_data["Transmit Frequency"]);
        if(Constants::CHANNEL_TYPE.indexOf(ch_data["Channel Type"]) != -1) 
            ch->channel_type = Constants::CHANNEL_TYPE.indexOf(ch_data["Channel Type"]);

        if(Constants::TX_POWER.indexOf(ch_data["Transmit Power"]) != -1) 
            ch->tx_power = Constants::TX_POWER.indexOf(ch_data["Transmit Power"]);

        if(Constants::BAND_WIDTH.indexOf(ch_data["Band Width"]) != -1) 
            ch->band_width = Constants::BAND_WIDTH.indexOf(ch_data["Band Width"]);

        if(Constants::CTCSS_CODE.indexOf(ch_data["CTCSS/DCS Decode"]) != -1){
            ch->ctcss_dcs_decode = 1;
            ch->ctcss_decode_tone = Constants::CTCSS_CODE.indexOf(ch_data["CTCSS/DCS Decode"]);
        }else if(Constants::DCS_CODE.indexOf(ch_data["CTCSS/DCS Decode"]) != -1){
            ch->ctcss_dcs_decode = 2;
            ch->dcs_decode_tone = Constants::DCS_CODE.indexOf(ch_data["CTCSS/DCS Decode"]);
        }

        if(Constants::CTCSS_CODE.indexOf(ch_data["CTCSS/DCS Encode"]) != -1){
            ch->ctcss_dcs_encode = 1;
            ch->ctcss_encode_tone = Constants::CTCSS_CODE.indexOf(ch_data["CTCSS/DCS Encode"]);
        }else if(Constants::DCS_CODE.indexOf(ch_data["CTCSS/DCS Encode"]) != -1){
            ch->ctcss_dcs_encode = 2;
            ch->dcs_encode_tone = Constants::DCS_CODE.indexOf(ch_data["CTCSS/DCS Encode"]);
        }

        ch->temp_contact_tg = ch_data["Contact TG/DMR ID"].toInt();
        ch->temp_radio_id_name = ch_data["Radio ID"];

        if(Constants::BUSY_LOCK.indexOf(ch_data["Busy Lock/TX Permit"]) != -1) 
            ch->busy_lock = Constants::BUSY_LOCK.indexOf(ch_data["Busy Lock/TX Permit"]);

        if(Constants::SQL_MODE.indexOf(ch_data["Squelch Mode"]) != -1) 
            ch->squelch_mode = Constants::SQL_MODE.indexOf(ch_data["Squelch Mode"]);

        if(Constants::PTT_ID.indexOf(ch_data["PTT ID"]) != -1) 
            ch->ptt_id = Constants::PTT_ID.indexOf(ch_data["PTT ID"]);
            
        // Official CPS exports the DMR color code as "Color Code" and the
        // time slot as "Slot" (1/2)
        if(ch_data.contains("Color Code")){
            ch->rx_color_code_idx = ch_data["Color Code"].toInt();
            ch->tx_color_code_idx = ch_data["Color Code"].toInt();
        }
        if(ch_data.contains("RX Color Code"))
            ch->rx_color_code_idx = ch_data["RX Color Code"].toInt();
        if(ch_data.contains("Slot")){
            int slot = ch_data["Slot"].toInt();
            if(slot == 1 || slot == 2) ch->time_slot = (slot == 2);
        }
        ch->temp_scan_list_name = ch_data["Scan List"];
        ch->temp_receive_group_name = ch_data["Receive Group List"];

        if(Constants::OFF_ON.indexOf(ch_data["PTT Prohibit"]) != -1) 
            ch->ptt_prohibit = Constants::OFF_ON.indexOf(ch_data["PTT Prohibit"]) == 1;

        if(Constants::OFF_ON.indexOf(ch_data["Reverse"]) != -1) 
            ch->reverse = Constants::OFF_ON.indexOf(ch_data["Reverse"]);

        if(Constants::OFF_ON.indexOf(ch_data["Slot Suit"]) != -1) 
            ch->slot_suit = Constants::OFF_ON.indexOf(ch_data["Slot Suit"]);

        if(Constants::OFF_ON.indexOf(ch_data["Call Confirmation"]) != -1) 
            ch->call_confirmation = Constants::OFF_ON.indexOf(ch_data["Call Confirmation"]);

        if(Constants::OFF_ON.indexOf(ch_data["Talk Around(Simplex)"]) != -1) 
            ch->talkaround = Constants::OFF_ON.indexOf(ch_data["Talk Around(Simplex)"]);

        if(Constants::OFF_ON.indexOf(ch_data["Work Alone"]) != -1) 
            ch->work_alone = Constants::OFF_ON.indexOf(ch_data["Work Alone"]);

        if(Constants::OFF_ON.indexOf(ch_data["Ranging"]) != -1) 
            ch->ranging= Constants::OFF_ON.indexOf(ch_data["Ranging"]);

        if(Constants::OFF_ON.indexOf(ch_data["APRS RX"]) != -1) 
            ch->aprs_rx = Constants::OFF_ON.indexOf(ch_data["APRS RX"]);

        // Optional columns, absent in older CSVs. An empty cell leaves the channel as it is, a value that does not parse is an error.
        auto cell = [&](const QString &column){ return ch_data.value(column).trimmed(); };
        auto badValue = [&](const QString &column){
            errors << QString("channel %1 '%2': invalid %3 '%4'").arg(idx + 1).arg(ch->name, column, cell(column));
        };
        if(const QString v = cell("APRS Report Type"); !v.isEmpty()){
            const int type = indexOfNoCase(Constants::APRS_REPORT_TYPE, v);
            if(type < 0) badValue("APRS Report Type"); else ch->aprs_report_type = type;
        }
        if(const QString v = cell("Digital APRS Report Channel"); !v.isEmpty()){
            bool ok = false;
            const int n = v.toInt(&ok);
            if(!ok || n < 1 || n > 8) badValue("Digital APRS Report Channel"); else ch->digital_aprs_report_channel = n - 1;
        }
        if(const QString v = cell("Exclude Roaming"); !v.isEmpty()){
            const int on = indexOfNoCase(Constants::OFF_ON, v);
            if(on < 0) badValue("Exclude Roaming"); else ch->exclude_channel_roaming = on;
        }
        if(const QString v = cell("SMS Confirmation"); !v.isEmpty()){
            const int on = indexOfNoCase(Constants::OFF_ON, v);
            if(on < 0) badValue("SMS Confirmation"); else ch->sms_confirmation = on;
        }
        if(const QString m = cell("DMR Mode"); !m.isEmpty()){
            static const QStringList modes = {"DMO Simplex", "Repeater", "DCDM/Double Slot", "DCDM TS Split"};
            const int mode = indexOfNoCase(modes, m);
            if(mode >= 0) ch->dmr_mode = mode;
            else if(m.compare("Simplex", Qt::CaseInsensitive) == 0) ch->dmr_mode = 0;
            else badValue("DMR Mode");
        }
        if(ch_data.contains("Contact") && !ch_data["Contact"].trimmed().isEmpty())
            ch->temp_contact_name = ch_data["Contact"].trimmed();
    }
}
void CsvList::parseRepeaterListData(){
    // przemienniki.net export: Callsign, Modes, TX Frequency, TX CTCSS,
    // RX Frequency, RX CTCSS, RX 1750, Duplex, Offset, Status, ...
    // The repeater's TX is the radio's RX and vice versa; the repeater's
    // RX CTCSS is the tone the radio must ENCODE to open it.
    int slot = 0;
    int roaming_slot = 0;
    int imported = 0;
    int updated = 0;
    int skipped = 0;
    QVector<Anytone::RoamingChannel*> new_roaming_channels;

    // Re-importing an updated repeater list refreshes existing channels in
    // place (matched by name), so nothing else in memory is touched and no
    // duplicates are created.
    QHash<QString, int> existing_channels;
    for(int i = 0; i < Anytone::Memory::channels.size(); i++){
        Anytone::Channel *c = Anytone::Memory::channels.at(i);
        if(c->rx_frequency > 0 && !c->name.isEmpty()) existing_channels[c->name] = i;
    }
    QHash<QString, int> existing_roaming;
    for(int i = 0; i < Anytone::Memory::roaming_channels.size(); i++){
        Anytone::RoamingChannel *c = Anytone::Memory::roaming_channels.at(i);
        if(c->rx_frequency > 0 && !c->name.isEmpty()) existing_roaming[c->name] = i;
    }

    auto ctcssIndex = [](const QString &v) -> int {
        bool ok = false;
        double f = v.toDouble(&ok);
        if(!ok || f <= 0) return -1;
        return Constants::CTCSS_CODE.indexOf(QString::number(f, 'f', 1));
    };

    auto channelForName = [&](const QString &name, bool &is_new) -> Anytone::Channel* {
        int idx = existing_channels.value(name, -1);
        if(idx >= 0){
            is_new = false;
            return Anytone::Memory::channels.at(idx);
        }
        is_new = true;
        while(slot < Anytone::Memory::channels.size()
              && Anytone::Memory::channels.at(slot)->rx_frequency > 0) slot++;
        if(slot >= Anytone::Memory::channels.size()){
            qDebug() << "WARN: No free channel slots left, stopping repeater import";
            return nullptr;
        }
        return Anytone::Memory::channels.at(slot++);
    };

    for(QHash<QString, QString> data : data_list){
        const bool is_fm = data["Modes"].contains("fm", Qt::CaseInsensitive);
        const bool is_dmr = data["Modes"].contains("dmr", Qt::CaseInsensitive);

        if(!is_fm && !is_dmr){
            qDebug() << "Repeater" << data["Callsign"] << "skipped (unsupported modes:" << data["Modes"] << ")";
            skipped++;
            continue;
        }

        if(is_fm){
            bool is_new = true;
            Anytone::Channel *ch = channelForName(data["Callsign"], is_new);
            if(!ch) break;
            if(is_new) imported++; else updated++;
            ch->name = data["Callsign"];
            ch->setFrequencyStr(data["TX Frequency"], data["RX Frequency"]);
            ch->channel_type = 0;   // A-Analog
            ch->band_width = 0;     // 12.5K - Polish band plan channel raster
            ch->tx_power = 2;       // High

            int encode_tone = ctcssIndex(data["RX CTCSS"]);
            if(encode_tone != -1){
                ch->ctcss_dcs_encode = 1;
                ch->ctcss_encode_tone = encode_tone;
            }
            int decode_tone = ctcssIndex(data["TX CTCSS"]);
            if(decode_tone != -1){
                ch->ctcss_dcs_decode = 1;
                ch->ctcss_decode_tone = decode_tone;
            }
        }

        if(is_dmr){
            // The export carries no color code or slot; CC1 is the de facto
            // standard (Brandmeister). Create one channel per time slot.
            for(int ts = 1; ts <= 2; ts++){
                bool is_new = true;
                Anytone::Channel *ch = channelForName(data["Callsign"] + " TS" + QString::number(ts), is_new);
                if(!ch) break;
                if(is_new) imported++; else updated++;
                ch->name = data["Callsign"] + " TS" + QString::number(ts);
                ch->setFrequencyStr(data["TX Frequency"], data["RX Frequency"]);
                ch->channel_type = 1;   // D-Digital
                ch->band_width = 0;     // 12.5K
                ch->tx_power = 2;       // High
                ch->rx_color_code_idx = 1;
                ch->tx_color_code_idx = 1;
                ch->time_slot = (ts == 2);
            }

            // Roaming channel for the same repeater (used by the radio to
            // hop between repeaters of the network while keeping the TG).
            int existing_rc = existing_roaming.value(data["Callsign"], -1);
            Anytone::RoamingChannel *rc = nullptr;
            if(existing_rc >= 0){
                rc = Anytone::Memory::roaming_channels.at(existing_rc);
            }else{
                while(roaming_slot < Anytone::Memory::roaming_channels.size()
                      && Anytone::Memory::roaming_channels.at(roaming_slot)->rx_frequency > 0) roaming_slot++;
                if(roaming_slot < Anytone::Memory::roaming_channels.size()){
                    rc = Anytone::Memory::roaming_channels.at(roaming_slot++);
                    new_roaming_channels.append(rc);   // only new ones get zoned
                }else{
                    qDebug() << "WARN: No free roaming channel slots for" << data["Callsign"];
                }
            }
            if(rc != nullptr){
                rc->name = data["Callsign"];
                rc->rx_frequency = qRound(data["TX Frequency"].toDouble() * 100000);
                rc->tx_frequency = qRound(data["RX Frequency"].toDouble() * 100000);
                rc->color_code = 1;
                rc->slot = 0;   // Slot1
            }
        }
    }

    // Group the new roaming channels into free roaming zones (max 64 each)
    int zone_idx = 0;
    int zone_no = 1;
    while(!new_roaming_channels.isEmpty()){
        while(zone_idx < Anytone::Memory::roaming_zones.size()
              && Anytone::Memory::roaming_zones.at(zone_idx)->channels.size() > 0) zone_idx++;
        if(zone_idx >= Anytone::Memory::roaming_zones.size()){
            qDebug() << "WARN: No free roaming zones left";
            break;
        }
        Anytone::RoamingZone *rz = Anytone::Memory::roaming_zones.at(zone_idx++);
        rz->name = QString("Roaming %1").arg(zone_no++);
        for(int i = 0; i < 64 && !new_roaming_channels.isEmpty(); i++){
            Anytone::RoamingChannel *rc = new_roaming_channels.takeFirst();
            rz->channels.append(rc);
            rz->channel_idxs.append(rc->id);   // linkReferences rebuilds from these
        }
    }

    qDebug().nospace() << "Repeater list: " << imported << " channels added, " << updated
                       << " updated, " << skipped << " repeaters skipped";
}
void CsvList::parseDigitalContactData(){
    qDebug() << data_list.size();
    int i = 0;
    int data_size = data_list.size();
    // Rows whose No. is not a slot of the contact database are counted and reported once: a wrong
    // column in a database of 100000 rows must not produce 100000 messages.
    int outside = 0;
    int first_outside_row = 0;
    QString first_outside_no;
    for(QHash<QString, QString> data : data_list){
        if(data_size > 100 && i % int(data_size/100) == 0) emit update2(i, data_size, "Importing Digital Contacts");
        int idx = data.contains("No.") ? data["No."].toInt() - 1 : i;
        if(idx < 0 || idx >= Anytone::Memory::digital_contacts.size()){
            if(outside++ == 0){
                first_outside_row = i + 1;
                first_outside_no = data.value("No.");
            }
            i++;
            continue;
        }
        Anytone::DigitalContact *dc = Anytone::Memory::digital_contacts.at(idx);
        dc->radio_id = data["Radio ID"].toInt();
        dc->callsign = data["Callsign"];
        dc->name = data["Name"];
        dc->city = data["City"];
        dc->state = data["State"];
        dc->country = data["Country"];
        dc->remarks = data["Remarks"];
        
        int call_type = Constants::CALL_TYPE.indexOf(data["Call Type"]);
        int call_alert = Constants::CALL_TYPE.indexOf(data["Call Alert"]);
        if(call_type != -1) dc->call_type = call_type;
        if(call_alert != -1) dc->call_alert = call_alert;
        i++;
    }
    if(outside > 0){
        errors << QString("%1 of %2 contact rows have a No. outside 1..%3 (first: row %4, No. '%5')")
                      .arg(outside).arg(data_size).arg(Anytone::Memory::digital_contacts.size()).arg(first_outside_row).arg(first_outside_no);
    }
}
void CsvList::parseDTMFEncode(){
    for(QHash<QString, QString> data : data_list){
        int idx = data["No."].toInt() - 1;
        Anytone::DTMFSettings *dtmf = Anytone::Memory::dtmf_settings;
        
    }
}
void CsvList::parseFM(){
    for(QHash<QString, QString> data : data_list){
        int idx = data["No."].toInt() - 1;
        Anytone::FM *fm = Anytone::Memory::fm_channels.at(idx);
        fm->frequency = qRound(data["Frequency[MHz]"].toDouble() * 100000);
        if(QStringList{"Del", "Add"}.indexOf(data["Scan"]) != -1) fm->scan_add = QStringList{"Del", "Add"}.indexOf(data["Scan"]);
    }
}
void CsvList::parseGPSRoaming(){
    int idx = 0;
    for(QHash<QString, QString> data : data_list){
        Anytone::GpsRoaming *gps = Anytone::Memory::gps_roaming_list.at(idx);
        gps->enabled = data["OnOff"].toInt();
        gps->zone_idx = data["Zone"].toInt();

        gps->lat_degree = data["Latitude Degree"].toInt();
        gps->north_south = data["North or South"].toInt();
        gps->long_degree =  data["Longtitude Degree"].toInt();
        gps->east_west= data["East or West"].toInt();

        gps->lat_minute = data["Latitude Minute"].toDouble();
        gps->lat_minute_decimal = data["Latitude Minute1"].toDouble();
        gps->long_minute = data["Longtitude Minute"].toDouble();
        gps->long_minute_decimal = data["Longtitude Minute1"].toDouble();
        
        gps->radius= data["Radius(Meter)"].toInt();
        
        idx += 1;
    }
}
void CsvList::parseHotKey_HotKey(){
    Anytone::Hotkey *hotkey = Anytone::Memory::hotkey;
    // QHash<QString, QString> data = list.at(0);
}
void CsvList::parseHotKey_QuickCall(){
    Anytone::Hotkey *hotkey = Anytone::Memory::hotkey;
    // QHash<QString, QString> data = list.at(0);
}
void CsvList::parseHotKey_State(){
    Anytone::Hotkey *hotkey = Anytone::Memory::hotkey;
    // QHash<QString, QString> data = list.at(0);
}
void CsvList::parseOptionalSettings(){
    Anytone::OptionalSettings *os = Anytone::Memory::optional_settings;
    QHash<QString, QString> data = data_list.at(0);
}
void CsvList::parsePrefabricatedSms(){
    for(QHash<QString, QString> data : data_list){
        int idx = data["No."].toInt() - 1;
        Anytone::PrefabricatedSms *sms = Anytone::Memory::prefabricated_sms_list.at(idx);
        sms->text = data["Text"];
    }
}
// Name-based lists: the rows fill the slots in file order ("No." is ignored) and are referred to by name. A file is
// stored only when every row is valid, so a rejected file leaves the list unchanged. Rows count from 1 after the header.
static void addRowError(QStringList &errors, int row, const QString &text){
    errors << QString("row %1: ").arg(row) + text;
}
static void addTooMany(QStringList &errors, int count, int capacity, const QString &what){
    if(count > capacity) errors << QString("%1 %2, the codeplug holds at most %3").arg(count).arg(what).arg(capacity);
}
// A name is 1..max_bytes bytes of UTF-8 (the width of its field in the radio) and unique in its list.
static QString nameProblem(const QString &name, int max_bytes, const QSet<QString> &used){
    if(name.isEmpty() || name.toUtf8().size() > max_bytes) return QString("Name must be 1..%1 bytes").arg(max_bytes);
    if(used.contains(name)) return QString("name '%1' is used twice").arg(name);
    return QString();
}
void CsvList::parseRadioIdData(){
    struct Entry { uint dmr_id; QString name; };
    QVector<Entry> entries;
    QSet<QString> names;
    int row = 0;
    for(const QHash<QString, QString> &data : data_list){
        row++;
        const QString name = data["Name"].trimmed();
        bool ok = false;
        const uint dmr_id = data["Radio ID"].trimmed().toUInt(&ok);
        if(!ok || dmr_id < 1 || dmr_id > 16777215){
            addRowError(errors, row, QString("Radio ID must be 1..16777215, got '%1'").arg(data["Radio ID"]));
            continue;
        }
        const QString problem = nameProblem(name, 26, names);
        if(!problem.isEmpty()){ addRowError(errors, row, problem); continue; }
        names.insert(name);
        entries.append({dmr_id, name});
    }
    addTooMany(errors, entries.size(), Anytone::Memory::radioids.size(), "radio ids");
    if(!errors.isEmpty()) return;

    for(int slot = 0; slot < Anytone::Memory::radioids.size(); slot++){
        Anytone::RadioId *rid = Anytone::Memory::radioids.at(slot);
        rid->dmr_id = slot < entries.size() ? entries.at(slot).dmr_id : 0;
        rid->name = slot < entries.size() ? entries.at(slot).name : QString();
    }
}
void CsvList::parseReceiveGroupCallList(){
    // Members are talk groups, given by name or by the DMR ID of a group call; the first match wins.
    const int group_call = Constants::CALL_TYPE.indexOf("Group Call");
    QHash<QString, Anytone::Talkgroup*> by_name;
    QHash<uint, Anytone::Talkgroup*> by_group_id;
    for(Anytone::Talkgroup *tg : Anytone::Memory::talkgroups){
        if(tg->dmr_id == 0) continue;
        if(!by_name.contains(tg->name)) by_name.insert(tg->name, tg);
        if(tg->call_type == group_call && !by_group_id.contains(tg->dmr_id)) by_group_id.insert(tg->dmr_id, tg);
    }

    struct Entry { QString name; QVector<uint16_t> tg_idxs; };
    QVector<Entry> groups;
    QSet<QString> names;
    int row = 0;
    for(const QHash<QString, QString> &data : data_list){
        row++;
        const QString name = data["Group Name"].isEmpty() ? data["Name"].trimmed() : data["Group Name"].trimmed();
        const QString problem = nameProblem(name, 32, names);
        if(!problem.isEmpty()){ addRowError(errors, row, problem); continue; }

        QVector<uint16_t> tg_idxs;
        bool unknown_member = false;
        for(const QString &raw : (data.contains("Members") ? data["Members"] : data["Contact"]).split('|', Qt::SkipEmptyParts)){
            const QString token = raw.trimmed();
            if(token.isEmpty()) continue;
            bool numeric = false;
            const uint id = token.toUInt(&numeric);
            Anytone::Talkgroup *tg = by_name.value(token, nullptr);
            if(!tg && numeric) tg = by_group_id.value(id, nullptr);
            if(!tg){
                addRowError(errors, row, QString("receive group '%1': no talkgroup named or numbered '%2'").arg(name, token));
                unknown_member = true;
            }else if(!tg_idxs.contains(tg->id)){
                tg_idxs.append(tg->id);
            }
        }
        if(unknown_member) continue;
        if(tg_idxs.isEmpty()){ addRowError(errors, row, QString("receive group '%1' has no members").arg(name)); continue; }
        if(tg_idxs.size() > 64){ addRowError(errors, row, QString("receive group '%1' has more than 64 members").arg(name)); continue; }
        names.insert(name);
        groups.append({name, tg_idxs});
    }
    addTooMany(errors, groups.size(), Anytone::Memory::receive_group_call_lists.size(), "receive groups");
    if(!errors.isEmpty()) return;

    for(int slot = 0; slot < Anytone::Memory::receive_group_call_lists.size(); slot++){
        Anytone::ReceiveGroup *rg = Anytone::Memory::receive_group_call_lists.at(slot);
        rg->name = slot < groups.size() ? groups.at(slot).name : QString();
        rg->tg_idxs = slot < groups.size() ? groups.at(slot).tg_idxs : QVector<uint16_t>();
        rg->talkgroups.clear();   // linkReferences rebuilds from tg_idxs
    }
}
void CsvList::parseRoamingChannel(){
    struct Entry { QString name; uint32_t rx_frequency; uint32_t tx_frequency; uint8_t color_code; uint8_t slot; };
    // 10 Hz units; the radio stores them as 8 decimal digits
    auto frequencyUnits = [](const QString &mhz_text, uint32_t &units){
        bool ok = false;
        const double mhz = mhz_text.toDouble(&ok);
        if(!ok || !(mhz > 0 && mhz < 1000)) return false;
        const int rounded = qRound(mhz * 100000);
        if(rounded < 1 || rounded > 99999999) return false;
        units = rounded;
        return true;
    };

    QVector<Entry> entries;
    QSet<QString> names;
    int row = 0;
    for(const QHash<QString, QString> &data : data_list){
        row++;
        const QString name = data["Name"].trimmed();
        const QString problem = nameProblem(name, 16, names);
        if(!problem.isEmpty()){ addRowError(errors, row, problem); continue; }

        Entry entry{name, 0, 0, 0, 0};
        if(!frequencyUnits(data["Receive Frequency"], entry.rx_frequency) || !frequencyUnits(data["Transmit Frequency"], entry.tx_frequency)){
            addRowError(errors, row, QString("roaming channel '%1': Receive and Transmit Frequency must be in MHz, above 0 and below 1000").arg(name));
            continue;
        }
        bool cc_ok = false;
        const int color_code = data["Color Code"].trimmed().toInt(&cc_ok);
        if(!cc_ok || color_code < 0 || color_code > 14){
            addRowError(errors, row, QString("roaming channel '%1': Color Code must be 0..14").arg(name));
            continue;
        }
        const QString slot_text = data["Slot"].trimmed();
        if(slot_text != "1" && slot_text != "2"){
            addRowError(errors, row, QString("roaming channel '%1': Slot must be 1 or 2").arg(name));
            continue;
        }
        entry.color_code = color_code;
        entry.slot = slot_text.toInt() - 1;
        names.insert(name);
        entries.append(entry);
    }
    addTooMany(errors, entries.size(), Anytone::Memory::roaming_channels.size(), "roaming channels");
    if(!errors.isEmpty()) return;

    for(int slot = 0; slot < Anytone::Memory::roaming_channels.size(); slot++){
        Anytone::RoamingChannel *rc = Anytone::Memory::roaming_channels.at(slot);
        const Entry entry = slot < entries.size() ? entries.at(slot) : Entry{QString(), 0, 0, 0, 0};
        rc->name = entry.name;
        rc->rx_frequency = entry.rx_frequency;
        rc->tx_frequency = entry.tx_frequency;
        rc->color_code = entry.color_code;
        rc->slot = entry.slot;
    }
}
void CsvList::parseRoamingZone(){
    // Members are roaming channels, given by name; the first match wins.
    QHash<QString, int> by_name;
    for(Anytone::RoamingChannel *rc : Anytone::Memory::roaming_channels)
        if(rc->rx_frequency > 0 && !by_name.contains(rc->name)) by_name.insert(rc->name, rc->id);

    struct Entry { QString name; QVector<int> channel_idxs; };
    QVector<Entry> zones;
    QSet<QString> names;
    int row = 0;
    for(const QHash<QString, QString> &data : data_list){
        row++;
        const QString name = (data.contains("Zone Name") ? data["Zone Name"] : data["Name"]).trimmed();
        const QString problem = nameProblem(name, 16, names);
        if(!problem.isEmpty()){ addRowError(errors, row, problem); continue; }

        QVector<int> channel_idxs;
        bool unknown_member = false;
        for(const QString &raw : (data.contains("Members") ? data["Members"] : data["Roaming Channel Member"]).split('|', Qt::SkipEmptyParts)){
            const QString member = raw.trimmed();
            if(member.isEmpty()) continue;
            if(!by_name.contains(member)){
                addRowError(errors, row, QString("roaming zone '%1': no roaming channel named '%2'").arg(name, member));
                unknown_member = true;
            }else{
                channel_idxs.append(by_name.value(member));
            }
        }
        if(unknown_member) continue;
        if(channel_idxs.isEmpty()){ addRowError(errors, row, QString("roaming zone '%1' has no members").arg(name)); continue; }
        if(channel_idxs.size() > 64){ addRowError(errors, row, QString("roaming zone '%1' has more than 64 members").arg(name)); continue; }
        names.insert(name);
        zones.append({name, channel_idxs});
    }
    addTooMany(errors, zones.size(), Anytone::Memory::roaming_zones.size(), "roaming zones");
    if(!errors.isEmpty()) return;

    for(int slot = 0; slot < Anytone::Memory::roaming_zones.size(); slot++){
        Anytone::RoamingZone *rz = Anytone::Memory::roaming_zones.at(slot);
        rz->name = slot < zones.size() ? zones.at(slot).name : QString();
        rz->channel_idxs = slot < zones.size() ? zones.at(slot).channel_idxs : QVector<int>();
        rz->channels.clear();   // linkReferences rebuilds from channel_idxs
    }
}
void CsvList::parseScanListData(){
    for(QHash<QString, QString> data : data_list){
        int idx = data["No."].toInt() - 1;
        Anytone::ScanList *sl = Anytone::Memory::scanlists.at(idx);

    }
}
void CsvList::parseTalkgroupData(){
    int row = 0;
    for(QHash<QString, QString> ch_data : data_list){
        int idx = ch_data["No."].toInt() - 1;
        row++;
        if(idx < 0 || idx >= Anytone::Memory::talkgroups.size()){
            qDebug() << "WARN: Invalid talkgroup index in CSV row" << row;
            continue;
        }
        Anytone::Talkgroup *tg = Anytone::Memory::talkgroups.at(idx);

        tg->dmr_id = ch_data["Radio ID"].toInt();
        tg->name = ch_data["Name"];

        if(Constants::CALL_TYPE.indexOf(ch_data["Call Type"]) != -1) 
            tg->call_type = Constants::CALL_TYPE.indexOf(ch_data["Call Type"]);

        if(Constants::CALL_ALERT.indexOf(ch_data["Call Alert"]) != -1) 
            tg->call_alert = Constants::CALL_ALERT.indexOf(ch_data["Call Alert"]);

    }
}
void CsvList::parseTone5Encode(){
    Anytone::Tone5Settings *tone5 = Anytone::Memory::tone5_settings;
    QHash<QString, QString> data = data_list.at(0);
}
void CsvList::parseTone2Encode(){
    Anytone::Tone2Settings *tone2 = Anytone::Memory::tone2_settings;
    QHash<QString, QString> data = data_list.at(0);
}
void CsvList::parseZoneData(){
    int row = 0;
    for(QHash<QString, QString> data : data_list){
        int idx = data["No."].toInt() - 1;
        row++;
        if(idx < 0 || idx >= Anytone::Memory::zones.size()){
            qDebug() << "WARN: Invalid zone index in CSV row" << row;
            continue;
        }
        Anytone::Zone *zone = Anytone::Memory::zones.at(idx);
        zone->name = data["Zone Name"];
        zone->hide = data["Zone Hide"].toInt();
        zone->a_channel_idx = 0;
        zone->b_channel_idx = 0;

        QStringList member_names = data["Zone Channel Member"].split("|");
        QStringList member_rx_freq = data["Zone Channel Member RX Frequency"].split("|");
        QStringList member_tx_freq = data["Zone Channel Member TX Frequency"].split("|");

        if(member_names.size() != member_rx_freq.size() || member_names.size() != member_tx_freq.size()){
            qDebug() << "WARN: Zone" << zone->name << "member/frequency count mismatch in CSV row" << row;
        }
        int member_count = qMin(member_names.size(), qMin(member_rx_freq.size(), member_tx_freq.size()));

        zone->temp_a_channel_name = {data["A Channel"], data["A Channel RX Frequency"], data["A Channel TX Frequency"]};
        zone->temp_b_channel_name = {data["B Channel"], data["B Channel RX Frequency"], data["B Channel TX Frequency"]};

        zone->temp_member_channels.clear();
        zone->temp_member_channel_idxs.clear();
        zone->channels.clear();

        for(int i = 0; i < member_count; i++){
            QString name = member_names.at(i);
            QString rx_freq = member_rx_freq.at(i);
            QString tx_freq = member_tx_freq.at(i);

            QVector<QString> member = {name, rx_freq, tx_freq};
            zone->temp_member_channels.append(member);
        }

    }
}
