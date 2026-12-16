#include "memory/friends.h"
#include <QHash>
#include <QSet>
#include <QStringList>

namespace Anytone::Friends {

int count(const QVector<DigitalContact*> &contacts){
    int n = 0;
    for(const DigitalContact *c : contacts) if(isFriend(*c)) n++;
    return n;
}

static QStringList splitCsvLine(const QString &line){
    QStringList out; QString cur; bool quoted = false;
    for(int i = 0; i < line.size(); i++){
        const QChar ch = line[i];
        if(quoted){
            if(ch == '"' && i + 1 < line.size() && line[i + 1] == '"'){ cur += '"'; i++; }
            else if(ch == '"') quoted = false;
            else cur += ch;
        } else if(ch == '"') quoted = true;
        else if(ch == ',') { out << cur.trimmed(); cur.clear(); }
        else cur += ch;
    }
    out << cur.trimmed();
    return out;
}

bool parseCsv(const QByteArray &csv, QList<Entry> &out, QString &error){
    const QStringList lines = QString::fromUtf8(csv).split('\n', Qt::SkipEmptyParts);
    if(lines.isEmpty()){ error = "friends CSV is empty"; return false; }
    QString first = lines[0].trimmed();
    if(first.startsWith(QChar(0xFEFF))) first.remove(0, 1);
    const QStringList head = splitCsvLine(first);
    if(head.size() < 2 || head[0] != "Name" || head[1] != "DMR ID"){ error = "friends CSV header must be: Name,DMR ID"; return false; }
    QSet<uint32_t> seen;
    for(int i = 1; i < lines.size(); i++){
        const QString l = lines[i].trimmed();
        if(l.isEmpty()) continue;
        const QStringList f = splitCsvLine(l);
        bool ok = false;
        const uint id = f.size() >= 2 ? f[1].toUInt(&ok) : 0;
        if(!ok || id == 0 || id > 16777215){ error = QString("friends CSV line %1: bad DMR ID").arg(i + 1); return false; }
        if(f[0].toUtf8().size() > 16){ error = QString("friends CSV line %1: name longer than 16 bytes").arg(i + 1); return false; }
        if(seen.contains(id)){ error = QString("friends CSV line %1: duplicate DMR ID %2").arg(i + 1).arg(id); return false; }
        seen.insert(id);
        out.push_back({f[0], id});
    }
    return true;
}

bool apply(QVector<DigitalContact*> &contacts, const QList<Entry> &entries, QString &error){
    QHash<uint32_t, DigitalContact*> privateById;
    int freeSlot = 0;
    for(DigitalContact *c : contacts){
        c->call_alert &= ~FLAG;
        if(c->radio_id > 0 && c->call_type == 0) privateById.insert(c->radio_id, c);
    }
    for(const Entry &e : entries){
        DigitalContact *c = privateById.value(e.radio_id, nullptr);
        if(!c){
            while(freeSlot < contacts.size() && contacts[freeSlot]->radio_id != 0) freeSlot++;
            if(freeSlot >= contacts.size()){ error = "digital contact list is full"; return false; }
            c = contacts[freeSlot];
            c->radio_id = e.radio_id; c->call_type = 0; c->name = e.name; c->call_alert = 0;
            privateById.insert(e.radio_id, c);
        }
        c->call_alert |= FLAG;
    }
    return true;
}
}
