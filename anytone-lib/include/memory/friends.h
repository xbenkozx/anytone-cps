#ifndef ANYTONE_FRIENDS_H
#define ANYTONE_FRIENDS_H

#include <QByteArray>
#include <QList>
#include <QString>
#include <QVector>
#include <cstdint>
#include "digital_contact.h"

// The radio has no separate friends table: a friend is a digital contact whose byte 5 (the Call Alert byte of the
// contact record) has bit 4 set. Layout as in qdmr, lib/d868uv_callsigndb.hh: EntryElement::Offset::friendFlag() = byte 5, bit 4.
namespace Anytone::Friends {
    constexpr uint8_t FLAG = 0x10;

    struct Entry {
        QString name;
        uint32_t radio_id = 0;
    };

    inline bool isFriend(const DigitalContact &c){ return c.radio_id > 0 && (c.call_alert & FLAG); }
    int count(const QVector<DigitalContact*> &contacts);

    // Parse "Name,DMR ID" CSV (header required, quotes allowed). Returns false and sets error on bad input.
    bool parseCsv(const QByteArray &csv, QList<Entry> &out, QString &error);

    // Make exactly the given entries the friend list: clear every friend flag, set it on the private-call
    // contact with the same DMR ID, and add a new private-call contact (in the first free slot) when the
    // ID is not in the contact list yet. Returns false and sets error if no slot is free.
    bool apply(QVector<DigitalContact*> &contacts, const QList<Entry> &entries, QString &error);
}
#endif
