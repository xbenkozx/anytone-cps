#include "codeplug_snapshot.h"
#include "settings_patch.h"
#include "constants.h"
#include "memory/anytone_memory.h"
#include "memory/channel.h"
#include "memory/fm.h"
#include "memory/zone.h"
#include "memory/scanlist.h"
#include "memory/radioid.h"
#include "memory/receive_group_call_list.h"
#include "memory/roaming_channel.h"
#include "memory/roaming_zone.h"
#include "memory/talkgroup.h"
#include "memory/hotkey.h"
#include "memory/prefabricated_sms.h"

using namespace Anytone;

namespace CodeplugSnapshot {
static QString chanKey(Channel *c){ return c ? QString("%1@%2/%3").arg(c->name, c->getRxFrequencyString(), c->getTxFrequencyString()) : QStringLiteral("-"); }
static QString tgLabel(int idx){
    if(idx < 0 || idx >= Memory::talkgroups.size()) return QString("#%1?").arg(idx);
    const Talkgroup *t = Memory::talkgroups[idx];
    return QString("%1(%2,%3)").arg(t->name).arg(t->dmr_id).arg(t->call_type < Constants::CALL_TYPE.size() ? Constants::CALL_TYPE[t->call_type] : "?");
}
static QString priorityLabel(const ScanList *sl, int v){
    if(v == 0xffff) return "Off";
    if(v == 0) return "Selected";
    const int pos = v - 1;
    return pos < sl->channels.size() ? sl->channels[pos]->name : QString("#%1?").arg(v);
}

QStringList take(){
    Memory::linkReferences();
    QStringList s;
    for(const RadioId *r : Memory::radioids) if(r->dmr_id) s << QString("radioid %1 = %2").arg(r->name).arg(r->dmr_id);
    for(const ReceiveGroup *g : Memory::receive_group_call_lists){
        if(g->name.isEmpty() && g->talkgroups.empty()) continue;
        QStringList m; for(const Talkgroup *t : g->talkgroups) m << tgLabel(t->id);
        s << QString("rxgroup %1 = %2").arg(g->name, m.join(";"));
    }
    for(RoamingChannel *r : Memory::roaming_channels)
        if(r->rx_frequency) s << QString("roamchannel %1 = rx %2 tx %3 cc %4 slot %5").arg(r->name, r->getRxFrequencyString(), r->getTxFrequencyString()).arg(r->color_code).arg(r->slot + 1);
    for(const RoamingZone *z : Memory::roaming_zones){
        if(z->name.isEmpty() && z->channels.isEmpty()) continue;
        QStringList m; for(const RoamingChannel *c : z->channels) m << c->name;
        s << QString("roamzone %1 = %2").arg(z->name, m.join(";"));
    }
    for(int i = 0; i < Memory::channels.size(); i++)   // the slot a channel sits in (CSV "No.") must survive too
        if(Memory::channels[i]->rx_frequency > 0) s << QString("slot %1 = %2").arg(i + 1).arg(chanKey(Memory::channels[i]));
    for(int i = 0; i < 100 && i < Memory::fm_channels.size(); i++)
        if(Memory::fm_channels[i]->frequency > 0) s << QString("fmbroadcast %1 = %2 MHz scan %3").arg(i + 1).arg(Memory::fm_channels[i]->getFrequencyString()).arg(Memory::fm_channels[i]->scan_add ? 1 : 0);
    for(Channel *c : Memory::channels){
        if(c->rx_frequency == 0) continue;
        const QString scan = c->scan_list_idx < Memory::scanlists.size() ? Memory::scanlists[c->scan_list_idx]->name : "None";
        const QString rxg = c->receive_group_call_list_idx < Memory::receive_group_call_lists.size() ? Memory::receive_group_call_lists[c->receive_group_call_list_idx]->name : "None";
        const QString rid = c->radio_id_idx < Memory::radioids.size() ? Memory::radioids[c->radio_id_idx]->name : "?";
        const QString type = c->aprs_report_type < Constants::APRS_REPORT_TYPE.size() ? Constants::APRS_REPORT_TYPE[c->aprs_report_type] : "?";
        s << QString("channel %1 = type %2 talkaround %3 contact %4 radioid %5 scanlist %6 rxgroup %7 aprs %8 aprs-ch %9 roaming-excluded %10 dmr-mode %11")
                 .arg(chanKey(c)).arg(c->channel_type).arg(c->talkaround ? 1 : 0)
                 .arg(c->channel_type != 0 ? tgLabel(c->contact_idx) : QString("-"), c->channel_type != 0 ? rid : QString("-"), scan, rxg, type)
                 .arg(c->digital_aprs_report_channel + 1).arg(c->exclude_channel_roaming ? 1 : 0).arg(c->dmr_mode);
        s << QString("channelbits %1 = slot %2 cc %3/%4 aprs-rx %5 sms-confirmation %6 sms-forbid %7 data-ack-disable %8 ranging %9")
                 .arg(chanKey(c)).arg(c->time_slot + 1).arg(c->rx_color_code_idx).arg(c->tx_color_code_idx)
                 .arg(c->aprs_rx ? 1 : 0).arg(c->sms_confirmation ? 1 : 0).arg(c->sms_forbid ? 1 : 0)
                 .arg(c->data_ack_disable ? 1 : 0).arg(c->ranging ? 1 : 0);
    }
    for(const Zone *z : Memory::zones){
        if(z->name.isEmpty()) continue;
        s << QString("zone %1 = %2 members, A %3, B %4").arg(z->name).arg(z->channels.size())
                 .arg(chanKey(z->a_channel_idx < z->channels.size() ? z->channels[z->a_channel_idx] : nullptr),
                      chanKey(z->b_channel_idx < z->channels.size() ? z->channels[z->b_channel_idx] : nullptr));
    }
    for(const ScanList *sl : Memory::scanlists){
        if(sl->name.isEmpty() && sl->channels.isEmpty()) continue;
        s << QString("scanlist %1 = members %2, select %3, p1 %4, p2 %5, revert %6, lookback %7/%8, dropout %9, dwell %10")
                 .arg(sl->name).arg(sl->channels.size()).arg(sl->priority_channel_select)
                 .arg(priorityLabel(sl, sl->priority_channel_1), priorityLabel(sl, sl->priority_channel_2))
                 .arg(sl->revert_channel < Constants::SCAN_LIST_REVERT_CHANNEL.size() ? Constants::SCAN_LIST_REVERT_CHANNEL[sl->revert_channel] : "?")
                 .arg(sl->lookback_time_a < Constants::SCAN_LIST_LOOK_BACK_TIME.size() ? Constants::SCAN_LIST_LOOK_BACK_TIME[sl->lookback_time_a] : "?")
                 .arg(sl->lookback_time_b < Constants::SCAN_LIST_LOOK_BACK_TIME.size() ? Constants::SCAN_LIST_LOOK_BACK_TIME[sl->lookback_time_b] : "?")
                 .arg(sl->dropout_delay_time < Constants::SCAN_LIST_DROPOUT_DELAY_DWELL_TIME.size() ? Constants::SCAN_LIST_DROPOUT_DELAY_DWELL_TIME[sl->dropout_delay_time] : "?")
                 .arg(sl->dwell_time < Constants::SCAN_LIST_DROPOUT_DELAY_DWELL_TIME.size() ? Constants::SCAN_LIST_DROPOUT_DELAY_DWELL_TIME[sl->dwell_time] : "?");
    }
    for(const HotkeyKey *k : Memory::hotkey->key_list)
        s << QString("hotkey %1 = mode %2 menu %3 call %4 digi %5 obj %6 content %7 -> %8").arg(k->name).arg(k->mode).arg(k->menu).arg(k->call_type).arg(k->digi_call_type)
                 .arg(k->call_obj).arg(k->content).arg(k->mode == 0 && k->call_type == 1 ? tgLabel(int(k->call_obj)) : QString("-"));
    for(int i = 0; i < Memory::prefabricated_sms_list.size(); i++)
        if(!Memory::prefabricated_sms_list[i]->text.isEmpty()) s << QString("sms %1 = %2").arg(i + 1).arg(Memory::prefabricated_sms_list[i]->text);
    for(const QString &l : CliSettings::snapshot()) s << "setting " + l;
    return s;
}
}
