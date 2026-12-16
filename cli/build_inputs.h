// File-based inputs of `anytone-cli build` that are not plain CsvList imports. Everything is resolved by name.
// The file formats are described in cli/README.md.
#pragma once
#include <QHash>
#include <QSet>
#include <QString>

namespace BuildInputs {
// Scan list CSV. Required columns: "Scan List Name,Member,Member RX Frequency,Member TX Frequency" (members joined by '|').
// Optional: "Priority Channel 1","Priority Channel 2" (member name, "Selected" or "Off"), "Revert Channel",
// "Dwell Time","Look Back Time A","Look Back Time B","Dropout Delay" (seconds, as the CPS lists them).
// Replaces every scan list. At most 50 members per list.
bool importScanLists(const QString &path);

// What every channel pointed to (by name) before any list was replaced.
struct ListNames {
    QSet<int> used;                            // ids of the channels that existed
    QHash<int, QString> radioId, rxGroup, scanList;
    QString roamingZone;
};
ListNames captureListNames();
// Call before the channel CSV import: resolveChannelLinks tells the channels of the CSV from all others by this mark.
void markChannelsNotInCsv();
// Re-point channels that were not rewritten from CSV at the same-named entry of the replaced lists.
bool restoreListNames(const ListNames &before, bool radioIdsReplaced, bool rxGroupsReplaced, bool roamingZonesReplaced, bool roamingZoneSetByFile);

// Links "Scan List", "Receive Group List", "Radio ID", "Contact" and "Contact TG/DMR ID" of the channel CSV; error on any miss.
// Channels that are not in the CSV keep their links; with scanListsReplaced their scan list is found again by name.
bool resolveChannelLinks(const ListNames &before, bool scanListsReplaced);
// Zone CSV: at most 250 channels per zone, "A Channel"/"B Channel" must be members of their zone.
bool checkZones();
// Digital contact database (stored in the .atd, written to the radio by contacts-tool only).
bool importContacts(const QString &path);
// Broadcast FM receiver list (radio FM menu). CSV header "Name,Frequency" (MHz); Name is kept in the .atd only, the
// D878UVII stores frequencies. At most 100 rows, each 87.5-108.0 MHz, no duplicates. Replaces the whole list.
bool importFmBroadcast(const QString &path);
// Hot keys: CSV "Key,Call,Contact". Key = a hot key slot ("Hot Key 1".."Hot Key 6", "Func Key+0".."Func Key+9", "Func Key+*",
// "Func Key+#"), Call = "Group Call", "Private Call", "All Call" or "Call Tip", Contact = name of a talkgroup/contact (must be unique).
// Slots not listed keep the value read from the radio.
bool importHotkeys(const QString &path);
// Prefab SMS texts: one message per line (UTF-8 file, printable ASCII, at most 99 characters, at most 100 lines).
// Replaces the whole list.
bool importSms(const QString &path);
}
